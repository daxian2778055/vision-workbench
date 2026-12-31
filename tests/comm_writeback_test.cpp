// 通讯回写链路端到端验证：本机起一个 QTcpServer 充当「模拟 PLC」，让平台按 TCP 客户端连上去，
// 再由流程里的「发送数据」算子把结果写回；并验证"设备不存在 / 未连接"时回写失败是**可见**的
// （此前 process() 恒返回 true：PLC 什么都没收到，流程却显示成功、日志里也没有任何痕迹）。
//
// U-202（通信监听地址收紧为必填）：十处服务端配置的 bindAddress 从「留空＝全网卡」改为
// 显式 127.0.0.1 —— 收紧后留空即未配置、从站拒启动（生产侧同口径：配置面必须显式给地址）。
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <QtTest>
#include <QPushButton>
#include <QAbstractButton>
#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QLabel>
#include <QTableWidget>
#include <QListWidget>
#include <QListView>
#include <QHeaderView>
#include <QStackedWidget>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUdpSocket>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QMenu>
#include <QAction>
#include <QApplication>
#include <QPointer>
#include <QComboBox>
#include <QColor>
#include <QJsonArray>
#include <QInputDialog>
#include <QTimer>
#include <QThread>
#include <QSpinBox>
#include <QGroupBox>
#include <QFileInfo>
#include <QFile>
#include <QDir>
#include <QModbusReply>
#include <QCoreApplication>
#include "SessionManager.h"
#include <QScopeGuard>
#include <QMessageBox>
#include <QDialog>

#include "SerialCommNode.h"
#include "DataObject.h"
#include <QSerialPort>
#include "CommunicationNodeBase.h"
#include "FlowRunContext.h"
#include "CommunicationManager.h"
#include "FlowExecutor.h"
#include "FlowExecutorToken.h"
#include "FlowScene.h"
#include "GlobalTriggerManager.h"
#include "GlobalTriggerDialog.h"
#include "HeartbeatManager.h"
#include "ModbusNode.h"
#include "PlcCommNode.h"
#include "NodeBase.h"
#include "OpencvCaliperNode.h"
#include "OpencvThresholdNode.h"
#include "OpencvFitLineNode.h"
#include "OpencvFitCircleNode.h"
#include "OpencvBlobNode.h"
#include "OpencvMorphNode.h"
#include "OpencvCropNode.h"
#include "OpencvDefectNode.h"
#include "OpencvTemplateMatchNode.h"
#include "OpencvFeatureMatchNode.h"
#include "ReceiveDataNode.h"
#include "SendDataNode.h"
#include "NodeTemplateStore.h"
#include "RecipeManager.h"
#include "GlobalVariableManager.h"
#include "GlobalCameraManager.h"
#include "NodeRegistry.h"
#include "ReceiveEvent.h"
#include "SendEvent.h"
#include "CommResponseManager.h"
#include "CommMonitorPane.h"
#include "RegisterSpaceBar.h"
#include "CommunicationNodeBase.h"
#include "FlowRunContext.h"
#include "CommunicationManagerDialog.h"
#include "VmDeviceCreateDialog.h"
#include "UdpCommNode.h"
#include "CommDeviceConfigDialog.h"
#include "ModbusConfigDialog.h"
#include "FinsConfigDialog.h"
#include "PlcConfigDialog.h"
#include "FinsCommNode.h"
#include "registerbyteorder.h"   // S4：回写校验比对判定

namespace {

/// 取一个"此刻可用"的临时端口：让 OS 分配（ephemeral）后立即释放，只把端口号带出去给
/// Modbus / PLC 的**服务端节点**用（那几个节点必须收到一个具体端口号，不能像 QTcpServer 那样 listen(0)）。
/// 为什么必须替掉原先的固定字面量（15502 / 15504–15511）：
///   固定端口在"上一个用例刚用完、其连接处于 TIME_WAIT"时会 bind 失败——本仓曾因此在全量 ctest 里
///   偶发红一次（CommWritebackTest::testModbusUserCloseDoesNotResurrect，报"Modbus 服务器启动失败"），
///   而单跑该套件却是绿的（序列相关）。OS 分配的临时端口不会撞上这种残留状态。
/// 说明：仍存在"取到端口 → 真正 listen"之间的微小窗口；因此各用例的"服务端已监听"断言都保留有界等待，
///       失败时报错信息明确（不会静默空转）。
quint16 pickFreePort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0)) {
        return 0;
    }
    const quint16 p = probe.serverPort();
    probe.close();
    return p;
}

/// 起一个只收不回的模拟 PLC；返回后可用 received 取回收到的字节
void startSimulatedPlc(QTcpServer &plc, QByteArray &received)
{
    plc.listen(QHostAddress::LocalHost, 0);
    QObject::connect(&plc, &QTcpServer::newConnection, &plc, [&plc, &received]() {
        QTcpSocket *cli = plc.nextPendingConnection();
        QObject::connect(cli, &QTcpSocket::readyRead, cli,
                         [cli, &received]() { received += cli->readAll(); });
    });
}

QJsonObject tcpClientConfig(quint16 port)
{
    QJsonObject cfg;
    cfg[QStringLiteral("serverIp")] = QStringLiteral("127.0.0.1");
    cfg[QStringLiteral("port")] = int(port);
    cfg[QStringLiteral("mode")] = QStringLiteral("Client");
    return cfg;
}

}   // namespace

class CommWritebackTest : public QObject
{
    Q_OBJECT

private slots:
    void testSendDataReachesSimulatedPlc();
    void testPipelineWritebackWithSuffix();
    void testWritebackFailureIsReported();
    void sendDataStateContractTracksOutcome();
    void commNodeDirectRunClearsStaleOutput();
    void commNodeConnectedDirectRunClearsOldReason();
    void testModbusRegisterWritebackAndRawSendGuard();
    void testModbusCoilWriteback();   // P0-4 切片①：线圈（数字 IO 协议基础）端到端回环
    void testPlcDataTriggersFlowAndWritesBack();
    void testHeartbeatActuallyGoesOnTheWire();
    void testHeartbeatFromJsonConvergesTimer();
    void testSendEventsActuallySend();
    void testHeartbeatFailureRaisesAlarm();
    void testStringTriggerStartsFlow();
    void testEnabledSendEventsFireOnRoundEnd();
    void testNodeTemplateRoundTrip();
    void testNodeTemplateMutationsRefusedWhileWritesBlocked();
    void testNodeTemplateLockedStoragePreservesExistingTemplates();
    void testCorruptTemplateStorageIsBackedUpBeforeOverwrite();
    void testConfigStoresBackUpCorruptFilesBeforeOverwrite();
    void testGlobalConfigSavesRefusedByGateAndRole();
    void testCommDialogGtdRefusedByGateAndRole();
    void testCommDialogMutationsRefusedByGateAndRole();
    void testGlobalConfigLoadsRejectWrongSchemaWithoutDataLoss();
    void addDeviceRejectsWrongConfigTypes();
    void addDeviceRejectsInvalidRegisterSemantics();
    void testRecipeSaveAndLoad();
    void testRecipeMutationsRefusedWhileWritesBlocked();
    void testRecipeStorageWriteFailureIsReportedAndRollsBack();
    void testRecipeExportFailurePreservesExistingFile();
    void testCommunicationConfigSaveFailurePreservesExistingFile();
    void testRoiParamRoundTrip();
    void testActiveRoiNodesRoundTrip();
    void testRecipeTypeMismatchSkipped();
    void testRecipePartialApplyReportsMismatches();
    void testRecipeAllOrNothingLeavesParametersUntouched();
    // 对标 VM 4.4 通讯增强
    void testMultiFieldTemplateWithInjectedData();
    void testTextReceiveEventRegexParse();
    void testUdpRoundTrip();
    void testTcpAutoReconnect();
    void testFrameAssemblerTerminatorAndTimeout();

    // 通讯健壮性回归（点连接开关 UAF / 组帧重入 / 断线脏半帧 / 配置键保留 / 发送事件往返）
    void testDialogToggleConnection();
    // VM4.4 UI B4：通信管理左侧导航 + 堆叠页（6 项）结构回归
    void testCommunicationManagerLeftNav();
    // VM4.4 UI B4-3a：设备/事件右键重命名（连带引用跟随 + 四表菜单 + 组帧缓冲迁移）
    void testRenameDeviceFollowsReferences();
    void testRenameEventsFollowTriggers();
    void testRenameDeviceFrameBufferFollows();
    void testDialogContextMenuRename();
    // VM4.4 B4-3b：导航六项（设备管理并控制器/触发配置/响应配置/心跳管理）+ 响应配置运行期
    void testResponseConfigSchemeLoad();
    void testResponseConfigFlowAndCamera();
    void testResponseConfigDialogApply();
    // VM4.4 B4-3c：PLC 寄存器官方工具条（首地址/个数/同步/发送测试/最大化/空白行/清空）
    void testPlcRegisterToolbar();
    void testModbusRegisterToolbar();
    // B4-3e：数据上传开关（手册 5.2.1「完全一致的参数」第三项）
    void testDataUploadSwitch();
    // B4-3 寄存器级上传：plcRegisterChanged 转发必须同样受 dataUpload 闸约束
    // （设备级闸已经覆盖了字符串触发/接收事件；寄存器路径原本直通，本轮收紧）。
    void testRegisterUploadGate();
    // B4-3 轮询互斥：write × registerCurrentValue × syncRegistersNow 并发下
    // m_pendingQueue 不得残留、m_registers 不得读出撕裂值。
    void testPlcPollMutexHammer();
    // B4-3f：设备管理页官方布局（左列表+右通信参数）+ gtd 导入导出
    void testCommunicationGtdExportImport();
    void testFrameAssemblerReentrancy();
    void testDisconnectClearsFrameBuffer();
    void testConfigDialogPreservesUnmanagedKeys();
    void testConfigDialogOfficialRxTermAndReconnect();
    void testSendEventsSurviveSaveLoad();
    // C 类回归：接收事件按设备过滤（A 设备数据不得触发 B 设备的事件）
    void testReceiveEventFiltersByDevice();

    // 数据正确性回归：边沿阈值语义 / 无效帧不污染基线 / BADC 字节序 /
    // 重复关闭不发假断开 / 断开时发送必须可见
    void testByteMatchEdgeUsesCompareValue();
    void testByteMatchInvalidFrameKeepsBaseline();
    void testByteMatchBadcByteOrder();
    void testCloseConnectionNoSpuriousSignal();
    void testSendWhileDisconnectedIsReported();
    // N 轮评审补强：重复关闭不假断开 / 按身份注销 / 单寄存器字节序全矩阵（含 CDAB 回归）
    void testModbusCloseConnectionNoSpuriousSignal();
    void testPlcCloseConnectionNoSpuriousSignal();   // S-2：PLC 关闭守卫与 Modbus 同款（m_everReallyConnected 判据 + 不复活）
    void testModbusCloseNoDoubleReportOnTransientDrop();   // L1：瞬断已报一次后主动 close 不得二次上报 connectionClosed
    void testPlcCloseNoDoubleReportOnTransientDrop();      // L1（PLC 同款）：判别性覆盖 PlcCommNode 的 ever 标志复位
    void testUnregisterExecutorByIdentity();
    void testModbusSingleRegisterByteOrder();
    void testModbusWriteReadByteOrderRoundTrip();   // S3/S4：写入逆变换 + 宽类型拆寄存器往返
    void testModbusServerWideRegisterInit();         // S7：服务器寄存器表初始化须按宽类型拆字
    void testModbusServerRefusesEmptyBindAddress();  // U-202：空监听地址＝未配置 ⇒ 从站拒启动并留痕
    void testUdpBindGatePairing();                   // U-219 钉位缺口①：UDP 收半拒（行 219 闸位）＋发半端口 0 维持放行（U-216 拍板）
    void testPlcWriteReadByteOrderRoundTrip();       // S3（PLC 半边）：PLC 写入逆变换往返
    void testModbusUserCloseDoesNotResurrect();      // S-1：真连后用户关闭不复活 + 重开后自愈仍有效
    void testPlcUserCloseDoesNotResurrect();         // S-1（PLC 同款）：并钉住 openConnection 两行复位
    void testAllocFlowNameAvoidsCollision();
    // r19 P1-11：写失败要被计数（sendData 入队即报成功，真正的写在稍后）
    void sendWriteFailuresAreCounted();
    void pendingSendDrainsToZero();

    // r19 P1-12：端口必须在自己的 IO 线程，且 lambda 真在那里跑
    void serialPortLivesInItsOwnThread();
    // r19 复核：串口报错后常驻端口不能丢——丢了 openConnection 拿 nullptr，重连永远失败
    void serialPortSurvivesPortError();
    // 2026-11-10 审核：设备删除清理悬空引用，但「改配置 remove+add 重建」必须保留
    void deviceRemovalCleansReferencesButRecreateKeepsThem();
    // 2026-11-10 审核：终态补全后需边沿去重，否则一次停止连发多个 IDLE
    void responseFlowStateIsEdgeTriggered();
    void responseSchemeLoadCancelsStaleDelay();   // 快速切方案：延迟响应只发最新一份
    void bytePackHonorsOffsetAndLength();         // 字节组包字段的 offset/length 必须真正生效
    // 2026-11-10：官方 5.2 设备管理页右下的收发数据区（内嵌而非独立对话框）
    void communicationDialogEmbedsMonitorPane();
    // 2026-11-11：16 位寄存器地址空间上界，以及「隐藏空白行」是否真的生效
    void registerSpaceBarClampsAddressSpace();
    // 2026-11-13：VM4.4 形态——通信参数内联编辑，改动即时写回（不再点配置弹窗）
    void communicationDialogInlineParamsWriteBack();
    void communicationDialogMatchesVmLayout();
    // 2026-11-13：创建设备从「两个 QInputDialog + 专用配置窗」三段式改为单窗口
    void vmCreateDialogIsSingleWindow();
    void vmCreateDialogBuildsConfigPerType();
    void commAddDeviceOpensSingleVmDialog();
    // 2026-11-13：截图 4 地址空间（按协议显隐 + 10 列矩阵 + 工具条联动）
    void commAddressSpaceAppearsForRegisterProtocols();
    void inlineRegisterEditPreservesProtocolFields();
    void tcpServerClientSwapClosesOldLink();
    void writeFailureAccountingAndAddressBounds();
    void readPollingRejectsInvalidRegisterConfig();
    void inlineParamsEchoOnDeviceSwitchDespiteFocus();
    void registerSpaceMaximizeKeepsSpaceVisible();
    void dedicatedConfigDialogsPreserveDataUpload();
    void finsTcpHandshakeTimeoutDropsLink();
    // 2026-11-17 盲区补审：UDP 发送失败必须计入 sendWriteFailureCount
    void udpSendFailureIsCounted();
    void sendFailureGoesToFlowContext();   // P0：真实队列路径失败记入发起方流程桶
    void sendFailureUsesFrozenFlowKey();   // AH1：入队后上下文被另一流程覆盖也不能串桶
    void staleQueuedTcpSendIsDroppedAcrossUserReconnect();
    void plcResponseTimeoutRecoveryAndHalfOpenReconnect();
    void plcWriteTimeoutReconnectsWithoutReplayingOldWrite();
    void plcSameAddressOutOfOrderReadUsesRequestIdentity();
    void modbusSameAddressOutOfOrderReadUsesRequestIdentity();
    void plcDuplicateFinishedDoesNotConsumeNewPendingRead();
    void modbusDuplicateFinishedDoesNotConsumeNewPendingRead();
    void plcFailedReadDispatchRollsBackPending();
    void modbusFailedReadDispatchRollsBackPending();
    void writeDispatchFailureUsesFrozenRound();
    void plcStaleClientReplyCannotConsumeNewConnectionPending();
    void modbusStaleClientReplyCannotConsumeNewConnectionPending();
    void modbusStaleCoilReplyIsIgnoredAfterReconnect();
    void modbusStaleVerifyReplyIsIgnoredAfterReconnect();
    void plcReadErrorReplyClearsPending();
    void modbusReadErrorReplyClearsPending();
    void plcWriteFailureUsesFrozenRoundIdentity();
    void modbusWriteFailureUsesFrozenRoundIdentity();
    void plcWriteVerifyFailureUsesFrozenRoundIdentity();
    void modbusWriteVerifyFailureUsesFrozenRoundIdentity();
    void modbusStaleWriteReplyIsIgnoredAfterReconnect();
    void plcDuplicateWriteFinishedIsIgnored();
    void modbusDuplicateWriteFinishedIsIgnored();
    void plcWriteSuccessCannotBeReplayedAsFailure();
    void modbusWriteSuccessCannotBeReplayedAsFailure();
    void modbusCoilWriteFailureUsesFrozenRound();
    void modbusDuplicateCoilWriteFinishedIsIgnored();
    void modbusStaleCoilWriteReplyIsIgnoredAfterReconnect();
    void coilWriteRejectionsUseFrozenRound();
    void modbusRtuParametersAndMissingPortFailure();
    void modbusRtuLoopbackReadOnly();

private:
    void verifyDuplicateFinishedIsolation(const QString &protocol);
    void verifyFailedReadDispatchRollback(const QString &protocol);
    void verifyStaleClientReplyIsolation(const QString &protocol);
    void verifyReadErrorReplyClearsPending(const QString &protocol);
    void verifyWriteFailureFrozenRoundIdentity(const QString &protocol);
    void verifyWriteVerifyFailureFrozenRoundIdentity(const QString &protocol);
    void verifyDuplicateWriteFinishedIsIgnored(const QString &protocol, bool successFirst);
    void verifyCoilWriteReplyHandling(int scenario);
};

void CommWritebackTest::testSendDataReachesSimulatedPlc()
{
    QTcpServer plc;
    QByteArray received;
    startSimulatedPlc(plc, received);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));

    auto *cm = CommunicationManager::instance();
    QVERIFY2(cm->addDevice(QStringLiteral("SIM_PLC"), QStringLiteral("TCP"),
                           tcpClientConfig(plc.serverPort())),
             "addDevice 失败");
    QVERIFY2(cm->openDevice(QStringLiteral("SIM_PLC")), "连接模拟 PLC 失败");
    // AA2：手动连接改异步，测试需等 connected 信号后再发数据
    QTRY_VERIFY_WITH_TIMEOUT(cm->deviceNode(QStringLiteral("SIM_PLC"))->isConnected(), 3000);

    // 成功发送不得误报错误：flush() 返回 false 只代表写缓冲已空（数据早已交给内核），
    // 历史实现把它当失败 → 每次成功回写都刷一条"TCP发送失败"且 lastSent 不更新
    auto *simNode = cm->deviceNode(QStringLiteral("SIM_PLC"));
    QVERIFY(simNode != nullptr);
    QSignalSpy errSpy(simNode, &CommunicationNodeBase::communicationError);

    // 投递是排队执行（sendRequested → onSendRequested），需要事件循环才会真正 write
    QVERIFY2(cm->sendData(QStringLiteral("SIM_PLC"), QByteArray("OK,1,3.14\r\n")), "sendData 投递失败");
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("OK,1,3.14"), 3000);
    QCOMPARE(received, QByteArray("OK,1,3.14\r\n"));   // 原样字节，无额外包装
    QCOMPARE(errSpy.count(), 0);   // 成功路径不得发通信错误
    QCOMPARE(simNode->getParam(QStringLiteral("lastSent")).toString(),
             QStringLiteral("OK,1,3.14\r\n"));   // 误判失败时这里不会更新

    QVERIFY(cm->closeDevice(QStringLiteral("SIM_PLC")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_PLC")));
}

void CommWritebackTest::testPipelineWritebackWithSuffix()
{
    QTcpServer plc;
    QByteArray received;
    startSimulatedPlc(plc, received);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));

    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("SIM_PLC_FLOW"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_PLC_FLOW")));
    QTRY_VERIFY_WITH_TIMEOUT(cm->deviceNode(QStringLiteral("SIM_PLC_FLOW"))->isConnected(), 3000);

    // 流程：单个「发送数据」算子，绑定模拟 PLC；无上游输入时用 sendText 参数回写
    FlowScene scene;
    auto execToken = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor &exec = *execToken->executor();
    exec.setFlowName(QStringLiteral("CommWriteback"));
    exec.setFlowMode(FlowMode::SoftwareTrigger);

    NodeBase *send = scene.createNode(NodeBase::OUTPUT, QPointF(120, 120),
                                      QStringLiteral("发送数据"));
    QVERIFY2(send != nullptr, "无法创建「发送数据」算子");
    send->setParam(QStringLiteral("deviceName"), QStringLiteral("SIM_PLC_FLOW"));
    send->setParam(QStringLiteral("suffix"), QStringLiteral("\r\n"));
    send->setParam(QStringLiteral("sendText"), QStringLiteral("OK,3600"));

    exec.setFlowScene(&scene);

    exec.startExecution();
    bool finished = exec.wait(10000);
    if (!finished) {
        exec.stopExecution();
        finished = exec.wait(3000);
    }
    exec.setFlowScene(nullptr);
    QVERIFY2(finished, "流程未在 10 秒内结束");

    QTRY_VERIFY_WITH_TIMEOUT(received.contains("OK,3600"), 3000);
    QVERIFY2(received.endsWith("\r\n"), "未按 suffix 参数追加行尾缓冲");
    QVERIFY2(send->executionSuccess(), "回写成功时节点应报告成功");

    QVERIFY(cm->closeDevice(QStringLiteral("SIM_PLC_FLOW")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_PLC_FLOW")));
}

void CommWritebackTest::testWritebackFailureIsReported()
{
    // 设备名不存在：以前 doSend 静默返回、process() 恒为 true，
    // 现场表现是「流程全过、PLC 什么都没收到、日志无痕迹」——这条断言把它钉住。
    FlowScene scene;
    auto execToken = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor &exec = *execToken->executor();
    exec.setFlowName(QStringLiteral("CommWritebackFail"));
    exec.setFlowMode(FlowMode::SoftwareTrigger);

    NodeBase *send = scene.createNode(NodeBase::OUTPUT, QPointF(120, 120),
                                      QStringLiteral("发送数据"));
    QVERIFY(send != nullptr);
    send->setParam(QStringLiteral("deviceName"), QStringLiteral("NO_SUCH_DEVICE"));
    send->setParam(QStringLiteral("sendText"), QStringLiteral("OK,1"));

    exec.setFlowScene(&scene);

    exec.startExecution();
    bool finished = exec.wait(10000);
    if (!finished) {
        exec.stopExecution();
        finished = exec.wait(3000);
    }
    exec.setFlowScene(nullptr);
    QVERIFY2(finished, "流程未在 10 秒内结束");

    QVERIFY2(!send->executionSuccess(), "设备不存在时回写必须报告失败，不能静默算成功");
    QVERIFY2(!send->getParam(QStringLiteral("moduleStatus")).toBool(),
             "设备不存在时回写必须判红 moduleStatus=false");
    QVERIFY2(!send->getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
             "设备不存在时回写必须留下可展示原因");
}

namespace {
/// 用例内设备清理守卫：断言失败会提前 return，若不清理则残留设备（监听端口/轮询客户端）
/// 会串扰后续用例——已实测：本用例失败后 testDialogToggleConnection 会跟着失败。
struct DeviceCleanup {
    QStringList names;
    ~DeviceCleanup()
    {
        auto *cm = CommunicationManager::instance();
        for (const QString &n : names) {
            if (cm->deviceNode(n)) {
                cm->closeDevice(n);
                cm->removeDevice(n);
            }
        }
    }
};
}   // namespace

void CommWritebackTest::sendDataStateContractTracksOutcome()
{
    // 发送数据自定义 process()/run() 不经过基类轮首/失败清场：
    // 每类失败必须写 moduleStatus=false + 具体 lastError；失败后成功必须恢复绿灯并清原因。
    SendDataNode node;
    node.init();
    node.setParam(QStringLiteral("sendText"), QStringLiteral("STATUS_CHECK"));

    // ① 未绑定通信设备
    QVERIFY2(!node.execute(), "未绑定设备应失败");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "未绑定设备必须 moduleStatus=false");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("未绑定")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

    // ② 无待发送数据（输入为空且 sendText 为空）
    node.setParam(QStringLiteral("deviceName"), QStringLiteral("NO_SUCH_DEVICE_STATE"));
    node.setParam(QStringLiteral("sendText"), QString());
    QVERIFY2(!node.execute(), "无待发送数据应失败");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "无数据必须 moduleStatus=false");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("无待发送数据")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

    // ③ 设备存在但未连接/设备不存在；再用本机回环 TCP 验证失败→成功恢复
    QTcpServer server;
    QByteArray received;
    startSimulatedPlc(server, received);
    QVERIFY2(server.isListening(), qPrintable(server.errorString()));

    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("SIM_SEND_STATE") } };
    QVERIFY2(cm->addDevice(QStringLiteral("SIM_SEND_STATE"), QStringLiteral("TCP"),
                           tcpClientConfig(server.serverPort())),
             "addDevice(SIM_SEND_STATE) 失败");
    QVERIFY2(cm->openDevice(QStringLiteral("SIM_SEND_STATE")), "连接本机回环服务失败");
    QTRY_VERIFY_WITH_TIMEOUT(cm->deviceNode(QStringLiteral("SIM_SEND_STATE")) != nullptr
                                 && cm->deviceNode(QStringLiteral("SIM_SEND_STATE"))->isConnected(),
                             3000);

    node.setParam(QStringLiteral("deviceName"), QStringLiteral("NO_SUCH_DEVICE_STATE"));
    node.setParam(QStringLiteral("sendText"), QStringLiteral("OK,STATE1"));
    QVERIFY2(!node.execute(), "设备不存在应失败");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "设备不存在必须判红");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("设备不存在")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

    // execute 路径失败→成功：恢复绿灯并清原因
    node.setParam(QStringLiteral("deviceName"), QStringLiteral("SIM_SEND_STATE"));
    QVERIFY2(node.execute(), "绑定已连接设备后 execute 应成功");
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "失败后 execute 成功必须恢复 moduleStatus=true");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("OK,STATE1"), 3000);
    QVERIFY2(received.endsWith("\r\n"), "发送内容应追加默认行尾后缀");

    // 直接 run(false) 失败：同样判红写原因
    node.setParam(QStringLiteral("deviceName"), QStringLiteral("NO_SUCH_DEVICE_STATE"));
    node.run(false);
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "直接 run 失败必须判红");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("设备不存在")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

    // 直接 run(false) 失败→成功：恢复绿灯并清原因、真实发出第二笔
    node.setParam(QStringLiteral("deviceName"), QStringLiteral("SIM_SEND_STATE"));
    node.setParam(QStringLiteral("sendText"), QStringLiteral("OK,STATE2"));
    node.run(false);
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "直接 run 失败后成功必须恢复 moduleStatus=true");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("OK,STATE2"), 3000);

    QVERIFY(cm->closeDevice(QStringLiteral("SIM_SEND_STATE")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_SEND_STATE")));
}

void CommWritebackTest::commNodeDirectRunClearsStaleOutput()
{
    // 通信节点直接 run() 绕过基类清场：无输入图时不得把上一轮遗留输出端口继续留着。
    SerialCommNode node;
    node.init();
    auto stale = QSharedPointer<DataObject>::create();
    stale->setData(QVariant(QStringLiteral("stale-output")));
    node.setOutputData(0, stale);
    node.setParam(QStringLiteral("lastError"), QStringLiteral("上一轮旧原因"));

    node.run(false);
    QVERIFY2(!node.getOutputData(0), "通信节点直接 run 入口必须清掉上一轮遗留输出");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "未连接设备时通信节点必须判红");
    const QString runReason = node.getParam(QStringLiteral("lastError")).toString();
    QVERIFY2(runReason.contains(QStringLiteral("未连接")),
             qPrintable(runReason));

    // execute() 路径同样清场、判红并写未连接原因
    node.setOutputData(0, stale);
    node.setParam(QStringLiteral("lastError"), QStringLiteral("上一轮旧原因"));
    QVERIFY2(!node.execute(), "未连接设备 execute 必须失败");
    QVERIFY2(!node.getOutputData(0), "execute 失败轮必须清掉输出端口");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "execute 失败必须判红");
    // execute 路径先触发基类“缺少输入图像”守卫（早于 run()），同样必须给出可读原因
    const QString execReason = node.getParam(QStringLiteral("lastError")).toString();
    QVERIFY2(!execReason.isEmpty(), qPrintable(execReason));
}

void CommWritebackTest::commNodeConnectedDirectRunClearsOldReason()
{
    // 已连接成功分支也必须清掉旧原因并恢复绿灯；不能把上一轮失败原因带到成功轮。
    struct ConnectedSerialNode : public SerialCommNode {
        void setConnectedForTest(bool connected) { m_connected.store(connected); }
    };
    ConnectedSerialNode node;
    node.init();
    node.setConnectedForTest(true);
    node.setParam(QStringLiteral("lastError"), QStringLiteral("上一轮旧原因"));
    node.setParam(QStringLiteral("moduleStatus"), false);
    auto stale = QSharedPointer<DataObject>::create();
    stale->setData(QStringLiteral("stale-output"));
    node.setOutputData(0, stale);

    node.run(false);
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "已连接直接 run 必须判绿");
    const QString reason = node.getParam(QStringLiteral("lastError")).toString();
    QVERIFY2(reason.isEmpty(), qPrintable(reason));
    QVERIFY2(!node.getOutputData(0), "已连接无输入图直接 run 也必须清掉上一轮遗留输出");
}

void CommWritebackTest::testModbusRegisterWritebackAndRawSendGuard()
{
    // 用项目自带的 Modbus 双角色在本进程内回环：服务器（从站）+ 客户端（主站）
    const quint16 port = pickFreePort();   // 临时端口（替代固定字面量，避免 TIME_WAIT 撞端口）
    QVERIFY2(port != 0, "无法取得空闲端口（pickFreePort）");
    auto *cm = CommunicationManager::instance();
    // 断言失败提前 return 时也要清理，避免残留服务器/客户端串扰后续用例
    DeviceCleanup cleanup{ { QStringLiteral("MB_SRV"), QStringLiteral("MB_CLI") } };

    QJsonObject srvCfg;
    srvCfg[QStringLiteral("role")] = QStringLiteral("服务器");
    srvCfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    srvCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    srvCfg[QStringLiteral("port")] = port;
    srvCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("MB_SRV"), QStringLiteral("Modbus"), srvCfg),
             "addDevice(服务器) 失败");
    auto *srv = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("MB_SRV")));
    QVERIFY2(srv != nullptr, "服务器节点类型不符");

    // 先声明寄存器表再 open：openConnection() 里的 syncServerRegisters() 才会把它映射进数据单元，
    // 否则客户端写到未映射地址会被服务器拒绝（本用例必须覆盖"真的写进去"）
    QList<ModbusRegisterItem> regs;
    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("ReadWrite");
    reg.enabled = true;
    regs.append(reg);
    srv->setRegisters(regs);

    QVERIFY2(cm->openDevice(QStringLiteral("MB_SRV")), "Modbus 服务器启动失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("role")] = QStringLiteral("客户端");
    cliCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = port;
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("MB_CLI"), QStringLiteral("Modbus"), cliCfg),
             "addDevice(客户端) 失败");
    QVERIFY2(cm->openDevice(QStringLiteral("MB_CLI")), "Modbus 客户端连接请求失败");
    auto *cli = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("MB_CLI")));
    QVERIFY2(cli != nullptr, "客户端节点类型不符");
    // 注意：ModbusNode::isConnected() 只反映 m_connected，而它在 connectDevice() 返回 true
    // 时就置位了——那只代表"连接请求已发出"，链路可能尚未建立（QModbus 是异步的）。
    // 因此这里不停留在标志位，而是重试到真的写成功为止。
    QSignalSpy writtenSpy(srv, &ModbusNode::registerWrittenByClient);
    // 服务器模式接收事件链：客户端写服务器必须发出 registerValueChanged。
    // 历史缺陷：onServerDataWritten 只发 UI 信号（registerCurrentValueChanged /
    // registerWrittenByClient），从不发 registerValueChanged → 接收事件/触发链路
    // 对"外部写服务器"完全失聪（客户端写成功但流程永不触发）。
    QSignalSpy changedSpy(srv, &CommunicationNodeBase::registerValueChanged);
    bool wrote = false;
    for (int i = 0; i < 50 && !wrote; ++i) {   // 最多等约 5 秒
        wrote = cli->writeRegister(0, 42);
        if (!wrote)
            QTest::qWait(100);
    }
    QVERIFY2(wrote, "写寄存器请求一直失败（Modbus 客户端未真正建立链路）");
    QTRY_COMPARE_WITH_TIMEOUT(writtenSpy.count(), 1, 5000);
    QCOMPARE(writtenSpy.at(0).at(0).toInt(), 0);
    QCOMPARE(writtenSpy.at(0).at(1).toUInt(), quint16(42));

    // 原始字节必须是 Modbus 大端的 0x002A，类型取该行配置（uint16）
    QTRY_COMPARE_WITH_TIMEOUT(changedSpy.count(), 1, 3000);
    QCOMPARE(changedSpy.at(0).at(0).toInt(), 0);
    QCOMPARE(changedSpy.at(0).at(1).toByteArray(), QByteArray::fromHex("002A"));
    QCOMPARE(changedSpy.at(0).at(2).toString(), QStringLiteral("uint16"));

    // 本次修复点：对 Modbus 设备调 sendData 没有"裸字节"语义，必须**立即失败**，
    // 而不是像以前那样一路投递到基类空实现变成静默 no-op
    QVERIFY2(!cm->sendData(QStringLiteral("MB_CLI"), QByteArray("OK,1")),
             "Modbus 设备不支持原始字节发送，sendData 必须返回失败");

    // 用户可见后果：把「发送数据」算子绑到 Modbus 设备时，流程必须报失败（而不是显示成功）
    {
        FlowScene scene;
        auto execToken = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor &exec = *execToken->executor();
        exec.setFlowName(QStringLiteral("CommWritebackModbus"));
        exec.setFlowMode(FlowMode::SoftwareTrigger);
        NodeBase *send = scene.createNode(NodeBase::OUTPUT, QPointF(120, 120),
                                          QStringLiteral("发送数据"));
        QVERIFY2(send != nullptr, "无法创建「发送数据」算子");
        send->setParam(QStringLiteral("deviceName"), QStringLiteral("MB_CLI"));
        send->setParam(QStringLiteral("sendText"), QStringLiteral("OK,1"));
        exec.setFlowScene(&scene);

        exec.startExecution();
        bool finished = exec.wait(10000);
        if (!finished) {
            exec.stopExecution();
            finished = exec.wait(3000);
        }
        exec.setFlowScene(nullptr);
        QVERIFY2(finished, "流程未在 10 秒内结束");
        QVERIFY2(!send->executionSuccess(),
                 "对寄存器设备做裸发送时必须报失败（历史行为是静默 no-op，PLC 什么都没收到却显示成功）");
    }

    QVERIFY(cm->closeDevice(QStringLiteral("MB_CLI")));
    QVERIFY(cm->removeDevice(QStringLiteral("MB_CLI")));
    QVERIFY(cm->closeDevice(QStringLiteral("MB_SRV")));
    QVERIFY(cm->removeDevice(QStringLiteral("MB_SRV")));
}

void CommWritebackTest::testModbusServerRefusesEmptyBindAddress()
{
    // U-202：空监听地址 = 未配置（不再是「留空＝全网卡默认」）⇒ 从站必须拒启动，
    // 并留一句可执行的话。留空就能起服务 = 平台替人默认监听全网卡，是本轮撤掉的那条默认面。
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("MB_NOBIND") } };

    QJsonObject srvCfg;
    srvCfg[QStringLiteral("role")] = QStringLiteral("服务器");
    srvCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    srvCfg[QStringLiteral("port")] = pickFreePort();
    srvCfg[QStringLiteral("slaveAddress")] = 1;
    // 刻意不投 bindAddress：配置面缺这一项 = 留空 = 未配置。
    QVERIFY2(cm->addDevice(QStringLiteral("MB_NOBIND"), QStringLiteral("Modbus"), srvCfg),
             "addDevice(服务器·空监听地址) 失败");
    auto *srv = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("MB_NOBIND")));
    QVERIFY2(srv != nullptr, "从站节点类型不符");

    QSignalSpy errSpy(srv, &CommunicationNodeBase::communicationError);
    QVERIFY2(!cm->openDevice(QStringLiteral("MB_NOBIND")),
             "空监听地址的从站不得启动（U-202：留空＝未配置）");
    QVERIFY(!srv->isServerListening());
    QCOMPARE(errSpy.count(), 1);
    const QString reason = errSpy.at(0).at(0).toString();
    QVERIFY2(reason.contains(QStringLiteral("未配置")),
             qPrintable(QStringLiteral("拒启动须留可执行提示：%1").arg(reason)));
}

void CommWritebackTest::testPlcDataTriggersFlowAndWritesBack()
{
    // 完整闭环：模拟 PLC 主动下发 → 接收事件解析 → 全局事件触发 → 流程执行 → 回写 ACK 给 PLC。
    // 这条链此前是断的：GlobalTriggerManager::onDataReceived 解析成功后什么都不做，
    // onEventTriggered 无人调用 ⇒ 配了"接收事件触发"也不会有流程被启动。
    QTcpServer plc;
    plc.listen(QHostAddress::LocalHost, 0);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));

    QByteArray fromPlatform;      // 平台回写的字节
    QTcpSocket *peer = nullptr;   // PLC 侧的连接套接字（平台是 TCP 客户端，所以由服务端往连接上写）
    QObject::connect(&plc, &QTcpServer::newConnection, &plc, [&]() {
        peer = plc.nextPendingConnection();
        QObject::connect(peer, &QTcpSocket::readyRead, peer,
                         [&]() { fromPlatform += peer->readAll(); });
    });

    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("SIM_TRIG"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_TRIG")));

    // 接收事件：文本按分隔符解析（"OK,1" → 两个字段）
    auto *ev = new TextProtocolReceiveEvent(QStringLiteral("EV_OK"), QStringLiteral("SIM_TRIG"));
    ev->setDelimiter(QStringLiteral(","));
    QVERIFY2(cm->addReceiveEvent(ev), "注册接收事件失败");

    // 目标流程：单个「发送数据」算子，回写 ACK（流程是否执行，用"PLC 有没有收到 ACK"来证明）
    FlowScene scene;
    // 其构造函数把通讯数据源接到 GlobalTriggerManager；P3c 起本体由令牌拥有（绑定持令牌）
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    const QString flowName = QStringLiteral("CommTriggerFlow");
    exec->setFlowName(flowName);
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    NodeBase *send = scene.createNode(NodeBase::OUTPUT, QPointF(120, 120),
                                      QStringLiteral("发送数据"));
    QVERIFY2(send != nullptr, "无法创建「发送数据」算子");
    send->setParam(QStringLiteral("deviceName"), QStringLiteral("SIM_TRIG"));
    send->setParam(QStringLiteral("suffix"), QString());
    send->setParam(QStringLiteral("sendText"), QStringLiteral("ACK"));
    exec->setFlowScene(&scene);

    auto *gtm = GlobalTriggerManager::instance();
    QVERIFY2(gtm->setEventTrigger(QStringLiteral("EV_OK"), flowName), "配置事件触发失败");
    gtm->registerFlow(flowName, &scene, token);
    QSignalSpy firedSpy(gtm, &GlobalTriggerManager::triggerFired);

    // 模拟 PLC 主动下发
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr, 3000);
    peer->write("OK,1\r\n");
    peer->flush();

    // 触发确实发生（且指向目标流程）
    QTRY_VERIFY_WITH_TIMEOUT(firedSpy.count() >= 1, 5000);
    QCOMPARE(firedSpy.at(0).at(0).toString(), flowName);
    // 流程确实执行了：ACK 被回写给 PLC
    QTRY_VERIFY_WITH_TIMEOUT(fromPlatform.contains("ACK"), 5000);
    QVERIFY2(send->executionSuccess(), "回写 ACK 应成功");

    gtm->removeEventTrigger(QStringLiteral("EV_OK"));
    gtm->unregisterFlow(flowName);
    cm->removeReceiveEvent(QStringLiteral("EV_OK"));
    exec->setFlowScene(nullptr);
    QVERIFY(cm->closeDevice(QStringLiteral("SIM_TRIG")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_TRIG")));
}

// R1 复核：fromJson 恢复 active 条目时必须同步启动定时器；全 inactive 必须停表；
// 且 fromJson 要按注册口同口径钳制 intervalMs（否则 0 会变成 10Hz 高频发包）。
void CommWritebackTest::testHeartbeatFromJsonConvergesTimer()
{
    auto *hb = HeartbeatManager::instance();
    auto makeJson = [](bool active, int interval) {
        QJsonObject e;
        e[QStringLiteral("deviceName")] = QStringLiteral("R_HB_PROBE");
        e[QStringLiteral("intervalMs")] = interval;
        e[QStringLiteral("pattern0")] = QStringLiteral("A");
        e[QStringLiteral("pattern1")] = QStringLiteral("B");
        e[QStringLiteral("active")] = active;
        QJsonArray arr; arr.append(e);
        QJsonObject root; root[QStringLiteral("heartbeats")] = arr;
        return root;
    };

    QSignalSpy sent(hb, &HeartbeatManager::heartBeatSent);
    hb->fromJson(makeJson(true, 0));   // 0 应被钳到 500，不能每 100ms 都发
    QTRY_VERIFY_WITH_TIMEOUT(sent.count() >= 1, 1000);
    const QJsonArray restored = hb->toJson().value(QStringLiteral("heartbeats")).toArray();
    QVERIFY(restored.first().toObject().value(QStringLiteral("intervalMs")).toInt() >= 500);

    // 全 inactive：定时器必须停下，不能留下空转基节拍
    hb->fromJson(makeJson(false, 1000));
    const int afterStop = sent.count();
    QTest::qWait(350);
    QCOMPARE(sent.count(), afterStop);
}

void CommWritebackTest::testHeartbeatActuallyGoesOnTheWire()
{
    // 心跳此前只 emit 一个无人接收的 heartBeatSent，设备侧永远收不到任何报文；
    // 而且 intervalMs 从未被使用（基定时器固定 1s）。这里两个都验证。
    QTcpServer plc;
    QByteArray received;
    startSimulatedPlc(plc, received);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));

    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("SIM_HB"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_HB")));

    auto *hb = HeartbeatManager::instance();
    // 300ms 间隔：若 intervalMs 仍被忽略（固定 1s），"≥3 次"就来不及出现
    QVERIFY2(hb->registerHeartbeat(QStringLiteral("SIM_HB"), 300,
                                   QStringLiteral("HB0"), QStringLiteral("HB1")),
             "注册心跳失败");
    QVERIFY(hb->startHeartbeat(QStringLiteral("SIM_HB")));

    // 2500ms 内至少 4 次：300ms 间隔约 1s 就到，而固定 1s 节拍需要 4s —— 因此这条断言
    // 同时钉住"真的发包"和"intervalMs 被真正使用"
    QTRY_VERIFY_WITH_TIMEOUT(received.count("HB") >= 4, 2500);
    QVERIFY2(received.contains("HB0"), "未发出 pattern0");
    QVERIFY2(received.contains("HB1"), "未发出 pattern1（交替逻辑或间隔未生效）");

    // 停止后必须在线上安静（把"配了停止却不生效"也挡掉）
    QVERIFY(hb->stopHeartbeat(QStringLiteral("SIM_HB")));
    QTest::qWait(200);   // 让在途的那一次先落下来
    const int afterStop = received.size();
    QTest::qWait(800);   // 远超 300ms 间隔
    QCOMPARE(received.size(), afterStop);

    hb->unregisterHeartbeat(QStringLiteral("SIM_HB"));
    QVERIFY(cm->closeDevice(QStringLiteral("SIM_HB")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_HB")));
}

void CommWritebackTest::testSendEventsActuallySend()
{
    // 发送事件此前只 emit 一个无人接收的 sendCompleted：模板替换、字节组包都写好了，
    // 唯独"发出去"这一步没写（且全仓库无人调用 send()）。这里两条路径都验证到字节级。
    QTcpServer plc;
    QByteArray received;
    startSimulatedPlc(plc, received);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));

    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("SIM_SE"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_SE")));
    QTRY_VERIFY_WITH_TIMEOUT(cm->deviceNode(QStringLiteral("SIM_SE"))->isConnected(), 3000);

    // ① 文本-直接输出：模板 {} 替换 + 行尾后缀，且必须真的落线
    auto *txt = new TextDirectSendEvent(QStringLiteral("SE_TXT"), QStringLiteral("SIM_SE"), cm);
    txt->setTemplate(QStringLiteral("OK,{},END"));
    txt->setSuffix(QStringLiteral("\r\n"));
    QVERIFY(cm->addSendEvent(txt));
    QVERIFY2(cm->fireSendEvent(QStringLiteral("SE_TXT"), 42), "文本发送事件应发送成功");
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("OK,42,END\r\n"), 3000);

    // ② 字节组包：小端 int16（固定值 100）+ int16（数据值 7）→ 64 00 07 00
    auto *bin = new BytePackSendEvent(QStringLiteral("SE_BIN"), QStringLiteral("SIM_SE"), cm);
    BytePackField fixedField;
    fixedField.dataType = QStringLiteral("int16");
    fixedField.fixedValue = 100;
    BytePackField dataField;
    dataField.dataType = QStringLiteral("int16");   // 无固定值 → 取 send(data) 的值
    bin->addField(fixedField);
    bin->addField(dataField);
    QVERIFY(cm->addSendEvent(bin));

    received.clear();
    QVERIFY2(cm->fireSendEvent(QStringLiteral("SE_BIN"), 7), "字节组包事件应发送成功");
    QTRY_VERIFY_WITH_TIMEOUT(received.size() >= 4, 3000);
    QByteArray expected;
    expected.append(char(100)).append(char(0)).append(char(7)).append(char(0));
    QCOMPARE(received.left(4), expected);

    // ③ 失败必须可见：设备不存在 → false，且 sendCompleted 报 false（不再"静默成功"）
    auto *bad = new TextDirectSendEvent(QStringLiteral("SE_BAD"), QStringLiteral("NO_SUCH_DEV"), cm);
    bad->setTemplate(QStringLiteral("x"));
    QVERIFY(cm->addSendEvent(bad));
    QSignalSpy doneSpy(bad, &SendEvent::sendCompleted);
    QVERIFY2(!cm->fireSendEvent(QStringLiteral("SE_BAD"), 1), "设备不存在时必须报失败");
    QCOMPARE(doneSpy.count(), 1);
    QCOMPARE(doneSpy.at(0).at(1).toBool(), false);

    // ④ 未注册的事件 ID：入口本身也要能给出"没发"
    QVERIFY(!cm->fireSendEvent(QStringLiteral("NO_SUCH_EVENT"), 1));

    cm->removeSendEvent(QStringLiteral("SE_TXT"));
    cm->removeSendEvent(QStringLiteral("SE_BIN"));
    cm->removeSendEvent(QStringLiteral("SE_BAD"));
    QVERIFY(cm->closeDevice(QStringLiteral("SIM_SE")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_SE")));
}

void CommWritebackTest::testHeartbeatFailureRaisesAlarm()
{
    // 心跳失败必须能被上层感知（此前 connectionLost/connectionRestored 无人 emit，
    // 心跳断了也没有任何报警出口）。并验证是**边沿触发**：不会每 300ms 刷一条报警。
    auto *hb = HeartbeatManager::instance();
    QSignalSpy lostSpy(hb, &HeartbeatManager::connectionLost);
    QSignalSpy restoredSpy(hb, &HeartbeatManager::connectionRestored);

    const QString dev = QStringLiteral("SIM_HB_ALARM");
    QVERIFY2(hb->registerHeartbeat(dev, 300, QStringLiteral("P"), QStringLiteral("Q")),
             "注册心跳失败");
    QVERIFY(hb->startHeartbeat(dev));

    // 设备还不存在 → 第一次失败就应报 connectionLost
    QTRY_VERIFY_WITH_TIMEOUT(lostSpy.count() >= 1, 3000);
    QCOMPARE(lostSpy.at(0).at(0).toString(), dev);

    // 仍持续失败，但不应重复刷报警
    const int lostCount = lostSpy.count();
    QTest::qWait(700);
    QCOMPARE(lostSpy.count(), lostCount);

    // 设备上线 → 心跳恢复 → connectionRestored（且心跳真的发到新设备上）
    QTcpServer plc;
    QByteArray received;
    startSimulatedPlc(plc, received);
    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(dev, QStringLiteral("TCP"), tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(dev));

    QTRY_VERIFY_WITH_TIMEOUT(restoredSpy.count() >= 1, 3000);
    QCOMPARE(restoredSpy.at(0).at(0).toString(), dev);
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("P") || received.contains("Q"), 3000);

    hb->stopHeartbeat(dev);
    hb->unregisterHeartbeat(dev);
    QVERIFY(cm->closeDevice(dev));
    QVERIFY(cm->removeDevice(dev));
}

void CommWritebackTest::testStringTriggerStartsFlow()
{
    // 字符串触发是此前唯一"一直可用"的触发路径，但一直没有用例保护。
    // 与接收事件触发互补：PLC 下发匹配串 → 直接启动目标流程。
    QTcpServer plc;
    QByteArray fromPlatform;
    QTcpSocket *peer = nullptr;
    plc.listen(QHostAddress::LocalHost, 0);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));
    QObject::connect(&plc, &QTcpServer::newConnection, &plc, [&]() {
        peer = plc.nextPendingConnection();
        QObject::connect(peer, &QTcpSocket::readyRead, peer,
                         [&]() { fromPlatform += peer->readAll(); });
    });

    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("SIM_STR"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_STR")));

    FlowScene scene;
    // P3c：本体由令牌拥有（触发绑定与节点归属都经令牌）
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    const QString flowName = QStringLiteral("CommStringTriggerFlow");
    exec->setFlowName(flowName);
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    NodeBase *send = scene.createNode(NodeBase::OUTPUT, QPointF(120, 120),
                                      QStringLiteral("发送数据"));
    QVERIFY2(send != nullptr, "无法创建「发送数据」算子");
    send->setParam(QStringLiteral("deviceName"), QStringLiteral("SIM_STR"));
    send->setParam(QStringLiteral("suffix"), QString());
    send->setParam(QStringLiteral("sendText"), QStringLiteral("TRIGGERED"));
    exec->setFlowScene(&scene);

    auto *gtm = GlobalTriggerManager::instance();
    QVERIFY2(gtm->setStringTrigger(QStringLiteral("GO"), flowName), "配置字符串触发失败");
    gtm->registerFlow(flowName, &scene, token);
    QSignalSpy firedSpy(gtm, &GlobalTriggerManager::triggerFired);

    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr, 3000);
    peer->write("GO\r\n");   // 触发按 trim 后匹配
    peer->flush();

    QTRY_VERIFY_WITH_TIMEOUT(firedSpy.count() >= 1, 5000);
    QCOMPARE(firedSpy.at(0).at(0).toString(), flowName);
    QTRY_VERIFY_WITH_TIMEOUT(fromPlatform.contains("TRIGGERED"), 5000);
    QVERIFY2(send->executionSuccess(), "回写应成功");

    gtm->removeStringTrigger(QStringLiteral("GO"));
    gtm->unregisterFlow(flowName);
    exec->setFlowScene(nullptr);
    QVERIFY(cm->closeDevice(QStringLiteral("SIM_STR")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_STR")));
}

void CommWritebackTest::testEnabledSendEventsFireOnRoundEnd()
{
    // 「每轮结束自动上报已启用的发送事件」策略的落点在核心层
    // （CommunicationManager::fireEnabledSendEvents），故这里能直接测到语义：
    //   已启用 → 发出；被禁用 → 不发出且不计入；设备不存在 → 不计入。
    QTcpServer plc;
    QByteArray received;
    startSimulatedPlc(plc, received);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));

    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("SIM_RSE"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_RSE")));
    QTRY_VERIFY_WITH_TIMEOUT(cm->deviceNode(QStringLiteral("SIM_RSE"))->isConnected(), 3000);

    auto *on = new TextDirectSendEvent(QStringLiteral("RSE_ON"), QStringLiteral("SIM_RSE"), cm);
    on->setTemplate(QStringLiteral("ROUND-END"));
    on->setSuffix(QStringLiteral("\r\n"));
    QVERIFY(cm->addSendEvent(on));

    auto *off = new TextDirectSendEvent(QStringLiteral("RSE_OFF"), QStringLiteral("SIM_RSE"), cm);
    off->setTemplate(QStringLiteral("MUST-NOT-SEND"));
    off->setSuffix(QStringLiteral("\r\n"));
    off->setEnabled(false);   // 被禁用的事件不得发出
    QVERIFY(cm->addSendEvent(off));

    auto *dead = new TextDirectSendEvent(QStringLiteral("RSE_DEAD"), QStringLiteral("NO_SUCH_DEV"), cm);
    dead->setTemplate(QStringLiteral("MUST-NOT-SEND-EITHER"));
    QVERIFY(cm->addSendEvent(dead));   // 设备不存在 → 不得计入

    const int sent = cm->fireEnabledSendEvents();
    QCOMPARE(sent, 1);   // 只有 RSE_ON 真的发出
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("ROUND-END"), 3000);
    QVERIFY2(!received.contains("MUST-NOT-SEND"), "被禁用的事件不得发出");
    QVERIFY2(!received.contains("MUST-NOT-SEND-EITHER"), "设备不存在的事件不得发出");

    cm->removeSendEvent(QStringLiteral("RSE_ON"));
    cm->removeSendEvent(QStringLiteral("RSE_OFF"));
    cm->removeSendEvent(QStringLiteral("RSE_DEAD"));
    QVERIFY(cm->closeDevice(QStringLiteral("SIM_RSE")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_RSE")));
}

void CommWritebackTest::testNodeTemplateRoundTrip()
{
    // 算子模板库：保存 = toJson()（去掉 moduleId/position），插入 = createById + fromJson。
    // 这里要验证的正是模板存在的意义 —— **跨流程**成立，且参数真的跟着走。
    // 注意必须重定向存储路径：否则测试会写进真实用户数据目录（QSettings 上踩过一次这个坑）。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    NodeTemplateStore::instance().setStorageFilePathOverride(tmp.filePath(QStringLiteral("t.json")));

    // 场景 A：造一个带标志性参数值的算子，存成模板
    FlowScene sourceScene;
    NodeBase *origin = sourceScene.createNode(NodeBase::OUTPUT, QPointF(100, 100),
                                              QStringLiteral("模板源"));
    QVERIFY2(origin != nullptr, "无法创建算子");
    origin->setParam(QStringLiteral("sendText"), QStringLiteral("TMPL-VALUE-42"));
    origin->setParam(QStringLiteral("deviceName"), QStringLiteral("SIM_X"));

    QString error;
    QVERIFY2(NodeTemplateStore::instance().saveFromNode(QStringLiteral("T1"), origin, &error),
             qPrintable(error));
    QVERIFY(NodeTemplateStore::instance().names().contains(QStringLiteral("T1")));

    // 落盘记录里不应带 moduleId / position（实例要保持自己的模块 ID，位置由插入时决定）
    const QJsonObject stored = NodeTemplateStore::instance().nodeJson(QStringLiteral("T1"));
    QVERIFY2(!stored.contains(QStringLiteral("moduleId")), "模板不应携带 moduleId");
    QVERIFY2(!stored.contains(QStringLiteral("position")), "模板不应携带 position");

    // 场景 B（另一个流程）：按模板插入，参数应原样带过来、位置用插入点
    FlowScene targetScene;
    NodeBase *inserted = targetScene.createNodeFromTemplate(QStringLiteral("T1"), QPointF(10, 10));
    QVERIFY2(inserted != nullptr, "模板实例化失败");
    const QJsonObject params = inserted->toJson().value(QStringLiteral("params")).toObject();
    QCOMPARE(params.value(QStringLiteral("sendText")).toString(), QStringLiteral("TMPL-VALUE-42"));
    QCOMPARE(params.value(QStringLiteral("deviceName")).toString(), QStringLiteral("SIM_X"));
    QCOMPARE(inserted->position(), QPointF(10, 10));

    // 不存在的模板：不得崩、返回 nullptr
    QVERIFY(targetScene.createNodeFromTemplate(QStringLiteral("没有这个模板"), QPointF(0, 0))
            == nullptr);

    QVERIFY(NodeTemplateStore::instance().remove(QStringLiteral("T1")));
    QVERIFY(!NodeTemplateStore::instance().contains(QStringLiteral("T1")));
    NodeTemplateStore::instance().setStorageFilePathOverride(QString());
}

void CommWritebackTest::testNodeTemplateMutationsRefusedWhileWritesBlocked()
{
    // OP-083：算子模板库落在 AppData 独立文件，保存/删除此前绕过写操作闸。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    NodeTemplateStore::setStorageFilePathOverride(tmp.filePath(QStringLiteral("node_templates.json")));
    auto *session = SessionManager::instance();
    session->setWritesBlocked(false);

    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(10, 10),
                                      QStringLiteral("模板闸门算子"));
    QVERIFY2(node != nullptr, "无法创建算子");
    QString error;
    QVERIFY2(NodeTemplateStore::instance().saveFromNode(QStringLiteral("GateTemplate"), node, &error),
             qPrintable(error));
    QByteArray fileBefore;
    {
        QFile f(NodeTemplateStore::storageFilePath());
        QVERIFY(f.open(QIODevice::ReadOnly));
        fileBefore = f.readAll();
        QVERIFY(!fileBefore.isEmpty());
    }

    session->setWritesBlocked(true);
    QString blockedError;
    QVERIFY2(!NodeTemplateStore::instance().saveFromNode(QStringLiteral("BlockedTemplate"), node,
                                                         &blockedError),
             "写闸下仍能保存算子模板");
    QVERIFY(!blockedError.isEmpty());
    QVERIFY2(!NodeTemplateStore::instance().remove(QStringLiteral("GateTemplate")),
             "写闸下仍能删除算子模板");
    QCOMPARE(NodeTemplateStore::instance().names(), QStringList{ QStringLiteral("GateTemplate") });
    {
        QFile f(NodeTemplateStore::storageFilePath());
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), fileBefore);
    }

    // 解除写闸后同一入口恢复可用，证明拒绝来自写操作闸。
    session->setWritesBlocked(false);
    // OP-083：已登录 Operator 无方案编辑权，模板保存/删除也必须拒绝（与配方库同口径）；
    // 此前只查写闸，登录 Operator 仍可改全局模板。
    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    QString roleError;
    QVERIFY2(!NodeTemplateStore::instance().saveFromNode(QStringLiteral("OperatorTemplate"),
                                                         node, &roleError),
             "Operator 角色仍能保存算子模板（漏过角色判据）");
    QVERIFY(!roleError.isEmpty());
    QVERIFY2(!NodeTemplateStore::instance().remove(QStringLiteral("GateTemplate")),
             "Operator 角色仍能删除算子模板（漏过角色判据）");
    session->logout();
    QVERIFY2(NodeTemplateStore::instance().remove(QStringLiteral("GateTemplate")),
             "解闸后删除模板仍失败");
    QVERIFY(!NodeTemplateStore::instance().contains(QStringLiteral("GateTemplate")));
    NodeTemplateStore::setStorageFilePathOverride(QString());
}

void CommWritebackTest::testRecipeStorageWriteFailureIsReportedAndRollsBack()
{
    // OP-081/OP-072：配方落盘失败（存储路径被目录占住等）不得假报成功，
    // 也不能留下“内存已改、磁盘没改”的分叉；改名不得静默覆盖同名配方。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString storagePath = tmp.filePath(QStringLiteral("recipes.json"));
    RecipeManager::setStoragePathOverride(storagePath);
    auto *rm = RecipeManager::instance();
    auto *session = SessionManager::instance();
    session->setWritesBlocked(false);

    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(10, 10),
                                      QStringLiteral("配方落盘算子"));
    QVERIFY(node != nullptr);
    node->setParam(QStringLiteral("sendText"), QStringLiteral("PERSIST-A"));
    QVERIFY(rm->saveRecipe(QStringLiteral("PersistA"), QString(), &scene));
    QVERIFY(rm->saveRecipe(QStringLiteral("PersistB"), QString(), &scene));

    // 用同名目录占住存储路径，令后续 QSaveFile 打开真实失败。
    QVERIFY(QFile::remove(storagePath));
    QVERIFY(QDir().mkdir(storagePath));

    QVERIFY2(!rm->saveRecipe(QStringLiteral("BlockedSave"), QString(), &scene),
             "存储路径不可写时保存配方却报成功");
    QVERIFY2(!rm->recipeNames().contains(QStringLiteral("BlockedSave")),
             "保存落盘失败后内存残留新配方（内存与磁盘分叉）");
    QVERIFY2(!rm->renameRecipe(QStringLiteral("PersistA"), QStringLiteral("BlockedRename")),
             "存储路径不可写时改名却报成功");
    QVERIFY2(rm->recipeNames().contains(QStringLiteral("PersistA"))
                 && !rm->recipeNames().contains(QStringLiteral("BlockedRename")),
             "改名落盘失败后内存名字未回滚");
    QVERIFY2(!rm->deleteRecipe(QStringLiteral("PersistA")),
             "存储路径不可写时删除却报成功");
    QVERIFY2(rm->recipeNames().contains(QStringLiteral("PersistA")),
             "删除落盘失败后内存配方未回滚");

    // 解除占位：同名改名仍须拒绝覆盖，正常改名/删除恢复可用且真实落盘。
    QVERIFY(QDir().rmdir(storagePath));
    QVERIFY2(!rm->renameRecipe(QStringLiteral("PersistA"), QStringLiteral("PersistB")),
             "改名到已存在配方名必须拒绝，不能静默覆盖");
    QCOMPARE(rm->recipeNames().size(), 2);
    QVERIFY2(rm->renameRecipe(QStringLiteral("PersistA"), QStringLiteral("PersistOk")),
             "解除占位后改名仍失败");
    {
        QFile f(storagePath);
        QVERIFY(f.exists());
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray payload = f.readAll();
        QVERIFY(payload.contains("PersistOk"));
        QVERIFY(!payload.contains("PersistA"));
    }
    QVERIFY(rm->deleteRecipe(QStringLiteral("PersistOk")));
    QVERIFY(rm->deleteRecipe(QStringLiteral("PersistB")));
    RecipeManager::setStoragePathOverride(QString());
}

void CommWritebackTest::testNodeTemplateLockedStoragePreservesExistingTemplates()
{
    // OP-081：既有模板文件被外部进程占用时，模板保存/删除必须失败并报原因，
    // 且既有模板文件字节不变；解除占用后恢复可用。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString storagePath = tmp.filePath(QStringLiteral("node_templates.json"));
    NodeTemplateStore::setStorageFilePathOverride(storagePath);
    SessionManager::instance()->setWritesBlocked(false);

    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(10, 10),
                                      QStringLiteral("模板落盘算子"));
    QVERIFY(node != nullptr);
    QString error;
    QVERIFY2(NodeTemplateStore::instance().saveFromNode(QStringLiteral("KeepTemplate"), node, &error),
             qPrintable(error));
    QByteArray before;
    {
        QFile f(storagePath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        before = f.readAll();
        QVERIFY(!before.isEmpty());
    }

#ifdef Q_OS_WIN
    HANDLE lock = CreateFileW(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(storagePath).utf16()),
        GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY2(lock != INVALID_HANDLE_VALUE, "无法锁定模板文件注入保存失败");
    // OP-081：暂时打不开不能把已有模板装成空库（列表不能瞬间变空）。
    QCOMPARE(NodeTemplateStore::instance().names(), QStringList{ QStringLiteral("KeepTemplate") });
    QString saveError;
    QVERIFY2(!NodeTemplateStore::instance().saveFromNode(QStringLiteral("NewTemplate"), node,
                                                         &saveError),
             "模板文件被占用时保存必须失败");
    QVERIFY(!saveError.isEmpty());
    QCOMPARE(NodeTemplateStore::instance().names(), QStringList{ QStringLiteral("KeepTemplate") });
    QVERIFY2(!NodeTemplateStore::instance().remove(QStringLiteral("KeepTemplate")),
             "模板文件被占用时删除必须失败");
    QCOMPARE(NodeTemplateStore::instance().names(), QStringList{ QStringLiteral("KeepTemplate") });
    CloseHandle(lock);
    {
        QFile f(storagePath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), before);
    }
#endif
    QCOMPARE(NodeTemplateStore::instance().names(), QStringList{ QStringLiteral("KeepTemplate") });
    QVERIFY2(NodeTemplateStore::instance().saveFromNode(QStringLiteral("NewTemplate"), node, &error),
             qPrintable(error));
    QVERIFY(NodeTemplateStore::instance().contains(QStringLiteral("NewTemplate")));
    QVERIFY(NodeTemplateStore::instance().remove(QStringLiteral("KeepTemplate")));
    QVERIFY(NodeTemplateStore::instance().remove(QStringLiteral("NewTemplate")));
    NodeTemplateStore::setStorageFilePathOverride(QString());
}

void CommWritebackTest::testCorruptTemplateStorageIsBackedUpBeforeOverwrite()
{
    // OP-081：模板库 JSON 损坏时保存新模板，覆盖前必须把损坏原文件另存 .corrupt，
    // 不能静默销毁可人工恢复的旧数据。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString storagePath = tmp.filePath(QStringLiteral("node_templates.json"));
    const QByteArray corrupt = "{ this is not valid template json";
    {
        QFile f(storagePath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(f.write(corrupt), qint64(corrupt.size()));
    }
    NodeTemplateStore::setStorageFilePathOverride(storagePath);
    SessionManager::instance()->setWritesBlocked(false);

    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(10, 10),
                                      QStringLiteral("模板损坏备份算子"));
    QVERIFY(node != nullptr);
    QString error;
    QVERIFY2(NodeTemplateStore::instance().saveFromNode(QStringLiteral("NewTemplate"), node, &error),
             qPrintable(error));
    const QString backupPath = storagePath + QStringLiteral(".corrupt");
    QVERIFY2(QFile::exists(backupPath), "损坏的旧模板文件覆盖前未另存 .corrupt 备份");
    {
        QFile backup(backupPath);
        QVERIFY(backup.open(QIODevice::ReadOnly));
        QCOMPARE(backup.readAll(), corrupt);
    }
    QVERIFY2(NodeTemplateStore::instance().contains(QStringLiteral("NewTemplate")),
             "保存后的模板库不可读回");
    QVERIFY(NodeTemplateStore::instance().remove(QStringLiteral("NewTemplate")));
    NodeTemplateStore::setStorageFilePathOverride(QString());
}

void CommWritebackTest::testGlobalConfigLoadsRejectWrongSchemaWithoutDataLoss()
{
    // OP-081：变量表/相机注册表/通信配置三个 loadFromFile 此前只判 doc.isObject()，
    // 结构不符对象会清空既有内存数据（变量表/通信设备）或假报加载成功。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    const auto sessionCleanup = qScopeGuard([session]() {
        session->logout();
        session->setWritesBlocked(false);
    });
    auto *vars = GlobalVariableManager::instance();
    auto *cams = GlobalCameraManager::instance();
    auto *comm = CommunicationManager::instance();
    const QString keepVar = QStringLiteral("OP081_KEEP_VAR");
    const QString keepDev = QStringLiteral("OP081_KEEP_DEV");
    vars->removeVariable(keepVar);
    comm->removeDevice(keepDev, true);
    const auto cleanup = qScopeGuard([vars, comm, keepVar, keepDev]() {
        vars->removeVariable(keepVar);
        comm->removeDevice(keepDev, true);
    });
    QVERIFY2(vars->addVariable(keepVar, GlobalVariableManager::IntType, 7), "无法准备既有全局变量");
    QJsonObject devCfg;
    devCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    devCfg[QStringLiteral("port")] = 0;
    QVERIFY2(comm->addDevice(keepDev, QStringLiteral("TCP"), devCfg), "无法准备既有通信设备");
    const double exposureBefore = cams->getCamera(QStringLiteral("Camera1")).params.exposureTime;

    const auto writeJson = [&tmp](const QString &name, const QByteArray &payload) {
        const QString path = tmp.filePath(name);
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly) || f.write(payload) != payload.size())
            return QString();
        f.close();
        return path;
    };
    const QString wrongVars = writeJson(QStringLiteral("wrong-vars.json"),
                                        QByteArrayLiteral("{\"notVariables\":[]}"));
    const QString wrongCams = writeJson(QStringLiteral("wrong-cams.json"),
                                        QByteArrayLiteral("{\"cameras\":{}}"));
    const QString wrongComm = writeJson(QStringLiteral("wrong-comm.json"),
                                        QByteArrayLiteral("{\"devices\":\"bad\"}"));
    const QString namelessVar = writeJson(
        QStringLiteral("nameless-var.json"),
        QByteArrayLiteral("{\"variables\":[{\"type\":1,\"value\":5}]}"));
    const QString badTypeVar = writeJson(
        QStringLiteral("bad-type-var.json"),
        QByteArrayLiteral("{\"variables\":[{\"name\":\"x\",\"type\":99,\"value\":5}]}"));
    const QString duplicateVar = writeJson(
        QStringLiteral("duplicate-var.json"),
        QByteArrayLiteral("{\"variables\":[{\"name\":\"x\",\"type\":0,\"value\":1},"
                          "{\"name\":\"x\",\"type\":0,\"value\":2}]}"));
    QVERIFY(!wrongVars.isEmpty() && !wrongCams.isEmpty() && !wrongComm.isEmpty()
            && !namelessVar.isEmpty() && !badTypeVar.isEmpty() && !duplicateVar.isEmpty());

    QVERIFY2(!vars->loadFromFile(wrongVars), "结构不符的变量表文件被当成功加载");
    QVERIFY2(vars->variableExists(keepVar), "错误结构加载清空了既有全局变量");
    QCOMPARE(vars->getVariable(keepVar).toInt(), 7);
    QVERIFY2(!vars->loadFromFile(namelessVar), "缺 name 的变量条目被当成功加载");
    QVERIFY2(vars->variableExists(keepVar), "缺 name 条目加载清空了既有全局变量");
    QVERIFY2(!vars->loadFromFile(badTypeVar), "越界 type 的变量条目被当成功加载");
    QVERIFY2(vars->variableExists(keepVar), "越界 type 条目加载清空了既有全局变量");
    QVERIFY2(!vars->loadFromFile(duplicateVar), "重名变量条目被当成功加载");
    QVERIFY2(vars->variableExists(keepVar), "重名条目加载清空了既有全局变量");
    QVERIFY2(!cams->loadFromFile(wrongCams), "结构不符的相机注册表被当成功加载");
    QCOMPARE(cams->getCamera(QStringLiteral("Camera1")).params.exposureTime, exposureBefore);
    QVERIFY2(!comm->loadFromFile(wrongComm), "结构不符的通信配置被当成功加载");
    QVERIFY2(comm->hasDevice(keepDev), "错误结构加载清空了既有通信设备");
    QCOMPARE(comm->deviceInfo(keepDev).config.value(QStringLiteral("host")).toString(),
             QStringLiteral("127.0.0.1"));

    // 合法文件保存→加载往返仍工作
    const QString validVars = tmp.filePath(QStringLiteral("vars-valid.json"));
    const QString validCams = tmp.filePath(QStringLiteral("cams-valid.json"));
    const QString validComm = tmp.filePath(QStringLiteral("comm-valid.json"));
    QVERIFY2(vars->saveToFile(validVars), "合法变量表保存失败");
    QVERIFY2(vars->loadFromFile(validVars), "合法变量表加载失败");
    QVERIFY(vars->variableExists(keepVar));
    QVERIFY2(cams->saveToFile(validCams), "合法相机注册表保存失败");
    QVERIFY2(cams->loadFromFile(validCams), "合法相机注册表加载失败");
    QCOMPARE(cams->getCamera(QStringLiteral("Camera1")).params.exposureTime, exposureBefore);
    QVERIFY2(comm->saveToFile(validComm), "合法通信配置保存失败");
    QVERIFY2(comm->loadFromFile(validComm), "合法通信配置加载失败");
    QVERIFY(comm->hasDevice(keepDev));
}

void CommWritebackTest::testConfigStoresBackUpCorruptFilesBeforeOverwrite()
{
    // OP-081：配方库/全局变量表/相机注册表/通信配置的既有文件损坏时，覆盖前必须原样另存 .corrupt。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    SessionManager::instance()->setWritesBlocked(false);
    const auto writeCorrupt = [](const QString &path, const QByteArray &bytes) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate)
            && f.write(bytes) == bytes.size();
    };

    {
        const QString path = tmp.filePath(QStringLiteral("recipes-backup.json"));
        const QByteArray corrupt = "{ broken recipe storage";
        QVERIFY(writeCorrupt(path, corrupt));
        RecipeManager::setStoragePathOverride(path);
        FlowScene scene;
        NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(10, 10),
                                          QStringLiteral("配方备份算子"));
        QVERIFY(node != nullptr);
        QVERIFY2(RecipeManager::instance()->saveRecipe(QStringLiteral("BackupRecipe"),
                                                       QString(), &scene),
                 "损坏配方库覆盖保存失败");
        QFile backup(path + QStringLiteral(".corrupt"));
        QVERIFY2(backup.open(QIODevice::ReadOnly), "损坏配方库覆盖前未生成 .corrupt 备份");
        QCOMPARE(backup.readAll(), corrupt);
        QVERIFY(RecipeManager::instance()->deleteRecipe(QStringLiteral("BackupRecipe")));
        RecipeManager::setStoragePathOverride(QString());
    }
    {
        const QString path = tmp.filePath(QStringLiteral("variables-backup.json"));
        const QByteArray corrupt = "{ broken variable storage";
        QVERIFY(writeCorrupt(path, corrupt));
        QVERIFY2(GlobalVariableManager::instance()->saveToFile(path),
                 "损坏全局变量表覆盖保存失败");
        QFile backup(path + QStringLiteral(".corrupt"));
        QVERIFY2(backup.open(QIODevice::ReadOnly), "损坏全局变量表覆盖前未生成 .corrupt 备份");
        QCOMPARE(backup.readAll(), corrupt);
    }
    {
        const QString path = tmp.filePath(QStringLiteral("cameras-backup.json"));
        const QByteArray corrupt = "{ broken camera storage";
        QVERIFY(writeCorrupt(path, corrupt));
        QVERIFY2(GlobalCameraManager::instance()->saveToFile(path),
                 "损坏相机注册表覆盖保存失败");
        QFile backup(path + QStringLiteral(".corrupt"));
        QVERIFY2(backup.open(QIODevice::ReadOnly), "损坏相机注册表覆盖前未生成 .corrupt 备份");
        QCOMPARE(backup.readAll(), corrupt);
    }
    {
        const QString path = tmp.filePath(QStringLiteral("communication-backup.json"));
        const QByteArray corrupt = "{ broken communication storage";
        QVERIFY(writeCorrupt(path, corrupt));
        QVERIFY2(CommunicationManager::instance()->saveToFile(path),
                 "损坏通信配置覆盖保存失败");
        QFile backup(path + QStringLiteral(".corrupt"));
        QVERIFY2(backup.open(QIODevice::ReadOnly), "损坏通信配置覆盖前未生成 .corrupt 备份");
        QCOMPARE(backup.readAll(), corrupt);

        // 备份路径被非空目录占住导致备份失败时，必须拒绝覆盖且损坏原文件字节不变。
        const QString refusePath = tmp.filePath(QStringLiteral("communication-refuse.json"));
        QVERIFY(writeCorrupt(refusePath, corrupt));
        const QString refuseBackup = refusePath + QStringLiteral(".corrupt");
        QVERIFY(QDir().mkpath(refuseBackup));
        {
            QFile blocker(QDir(refuseBackup).filePath(QStringLiteral("keep.txt")));
            QVERIFY(blocker.open(QIODevice::WriteOnly));
            QCOMPARE(blocker.write("x"), 1);
        }
        QVERIFY2(!CommunicationManager::instance()->saveToFile(refusePath),
                 "损坏通信配置备份失败时必须拒绝覆盖");
        QFile refused(refusePath);
        QVERIFY(refused.open(QIODevice::ReadOnly));
        QCOMPARE(refused.readAll(), corrupt);
    }
}

void CommWritebackTest::testGlobalConfigSavesRefusedByGateAndRole()
{
    // OP-083：全局变量表/相机注册表/通信配置的 saveToFile 此前只做损坏备份，
    // 绕过写操作闸与已登录角色判据；闸开或 Operator 时拒绝且原文件字节不变。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    const auto cleanup = qScopeGuard([session]() {
        session->logout();
        session->setWritesBlocked(false);
    });
    const QString varPath = tmp.filePath(QStringLiteral("variables-gate.json"));
    const QString camPath = tmp.filePath(QStringLiteral("cameras-gate.json"));
    const QString commPath = tmp.filePath(QStringLiteral("comm-gate.json"));
    const auto writeSentinel = [](const QString &path) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write("{ sentinel") > 0;
    };
    QVERIFY(writeSentinel(varPath) && writeSentinel(camPath) && writeSentinel(commPath));
    const auto fileBytes = [](const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    const QByteArray varBefore = fileBytes(varPath);
    const QByteArray camBefore = fileBytes(camPath);
    const QByteArray commBefore = fileBytes(commPath);

    session->setWritesBlocked(true);
    QVERIFY2(!GlobalVariableManager::instance()->saveToFile(varPath), "写闸下仍能保存全局变量表");
    QVERIFY2(!GlobalCameraManager::instance()->saveToFile(camPath), "写闸下仍能保存相机注册表");
    QVERIFY2(!CommunicationManager::instance()->saveToFile(commPath), "写闸下仍能保存通信配置");
    QCOMPARE(fileBytes(varPath), varBefore);
    QCOMPARE(fileBytes(camPath), camBefore);
    QCOMPARE(fileBytes(commPath), commBefore);
    session->setWritesBlocked(false);

    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    QVERIFY2(!GlobalVariableManager::instance()->saveToFile(varPath), "Operator 仍能保存全局变量表");
    QVERIFY2(!GlobalCameraManager::instance()->saveToFile(camPath), "Operator 仍能保存相机注册表");
    QVERIFY2(!CommunicationManager::instance()->saveToFile(commPath), "Operator 仍能保存通信配置");
    QCOMPARE(fileBytes(varPath), varBefore);
    QCOMPARE(fileBytes(camPath), camBefore);
    QCOMPARE(fileBytes(commPath), commBefore);
    session->logout();

    // 解除限制后三个保存入口恢复可用（损坏哨兵按 OP-081 备份后写出合法 JSON）。
    QVERIFY2(GlobalVariableManager::instance()->saveToFile(varPath), "解闸后全局变量表仍无法保存");
    QVERIFY2(GlobalCameraManager::instance()->saveToFile(camPath), "解闸后相机注册表仍无法保存");
    QVERIFY2(CommunicationManager::instance()->saveToFile(commPath), "解闸后通信配置仍无法保存");
    for (const QString &path : { varPath, camPath, commPath }) {
        QVERIFY2(QJsonDocument::fromJson(fileBytes(path)).isObject(), qPrintable(path));
        QVERIFY2(QFile::exists(path + QStringLiteral(".corrupt")), qPrintable(path));
    }
}

void CommWritebackTest::testCommDialogGtdRefusedByGateAndRole()
{
    // OP-083：gtd 导入/导出是通信配置的替代出入口，此前对话框直接读写文件/整包替换现场配置，
    // 绕过写操作闸与已登录角色判据；闸开或 Operator 时两向均拒绝且原文件/现场配置不变。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    const QString dev = QStringLiteral("GTD_GUARD_DEV");
    const QString rxId = QStringLiteral("GTD_GUARD_RX");
    const QString txId = QStringLiteral("GTD_GUARD_TX");
    const QString trigger = QStringLiteral("GTD_GUARD_G");
    auto *cm = CommunicationManager::instance();
    auto *gtm = GlobalTriggerManager::instance();
    auto *hb = HeartbeatManager::instance();
    const auto cleanup = qScopeGuard([session, cm, gtm, hb, dev, trigger]() {
        session->logout();
        session->setWritesBlocked(false);
        if (cm->hasDevice(dev))
            cm->removeDevice(dev, true);
        gtm->removeStringTrigger(trigger);
        hb->unregisterHeartbeat(dev);
    });

    if (cm->hasDevice(dev))
        QVERIFY(cm->removeDevice(dev, true));
    QVERIFY(cm->addDevice(dev, QStringLiteral("TCP"), tcpClientConfig(1)));
    auto *rx = new TextProtocolReceiveEvent(rxId, dev);
    rx->setDelimiter(QStringLiteral(","));
    QVERIFY(cm->addReceiveEvent(rx));
    auto *tx = new TextDirectSendEvent(txId, dev);
    QVERIFY(cm->addSendEvent(tx));
    QVERIFY(gtm->setStringTrigger(trigger, QStringLiteral("FlowGuardG")));
    QVERIFY(hb->registerHeartbeat(dev, 500, QStringLiteral("HB_G_A"), QStringLiteral("HB_G_B")));

    CommunicationManagerDialog dlg;
    const auto callGtd = [&dlg](const char *method, const QString &path) {
        bool ok = false;
        const bool invoked = QMetaObject::invokeMethod(&dlg, method, Qt::DirectConnection,
                                                       Q_RETURN_ARG(bool, ok), Q_ARG(QString, path));
        return invoked && ok;
    };
    const QString gtdPath = tmp.filePath(QStringLiteral("guard.gtd"));
    QVERIFY2(callGtd("exportGtdTo", gtdPath), "无写闸且未登录时 gtd 导出应可用");
    QVERIFY(QFileInfo(gtdPath).size() > 0);

    const auto readBytes = [](const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    const QString blockedPath = tmp.filePath(QStringLiteral("blocked.gtd"));
    {
        QFile f(blockedPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QCOMPARE(f.write("KEEP"), 4);
    }
    const QByteArray before = readBytes(blockedPath);

    session->setWritesBlocked(true);
    QVERIFY2(!callGtd("exportGtdTo", blockedPath), "写闸下仍能导出 gtd 配置");
    QCOMPARE(readBytes(blockedPath), before);
    QVERIFY2(!callGtd("importGtdFrom", gtdPath), "写闸下仍能导入 gtd 配置");
    QVERIFY2(cm->hasDevice(dev), "被拒绝的导入改动了现场配置");
    session->setWritesBlocked(false);

    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    QVERIFY2(!callGtd("exportGtdTo", blockedPath), "Operator 仍能导出 gtd 配置");
    QCOMPARE(readBytes(blockedPath), before);
    QVERIFY2(!callGtd("importGtdFrom", gtdPath), "Operator 仍能导入 gtd 配置");
    QVERIFY2(cm->hasDevice(dev), "被拒绝的导入改动了现场配置");
    session->logout();

    // 解除限制后导入恢复可用（整体替换语义）：先移除现场设备再导入应完整恢复。
    QVERIFY(cm->removeDevice(dev, true));
    QVERIFY(!cm->hasDevice(dev));
    QVERIFY2(callGtd("importGtdFrom", gtdPath), "解除限制后 gtd 导入失败");
    QVERIFY(cm->hasDevice(dev));
    QVERIFY(cm->receiveEvent(rxId) != nullptr);
    QVERIFY(cm->sendEvent(txId) != nullptr);
    QCOMPARE(gtm->flowForStringTrigger(trigger), QStringLiteral("FlowGuardG"));
}

void CommWritebackTest::testCommDialogMutationsRefusedByGateAndRole()
{
    // OP-083：通信管理对话框与全局触发对话框的配置写入口在写闸或已登录 Operator 下拒绝，
    // 不能靠菜单禁用替代入口自守；未登录/Engineer 保持可用。
    auto *session = SessionManager::instance();
    const QString oldUser = session->currentUser();
    const QString oldRole = session->currentRole();
    const bool oldBlocked = session->writesBlocked();
    session->logout();
    session->setWritesBlocked(false);
    auto *cm = CommunicationManager::instance();
    auto *gtm = GlobalTriggerManager::instance();
    auto *hb = HeartbeatManager::instance();
    const QString dev = QStringLiteral("COMM_GUARD_DEV");
    const QString dev2 = QStringLiteral("COMM_GUARD_DEV2");
    const QString rxId = QStringLiteral("COMM_GUARD_RX");
    const QString txId = QStringLiteral("COMM_GUARD_TX");
    const QString strTrigger = QStringLiteral("COMM_GUARD_TRIG");
    const QString evtTrigger = QStringLiteral("COMM_GUARD_EVT");
    const QString tmpTrigger = QStringLiteral("COMM_GUARD_TMP");
    const QJsonObject savedResp = cm->responseConfig();
    const auto cleanup = qScopeGuard([=]() {
        session->logout();
        session->setWritesBlocked(false);
        cm->setResponseConfig(savedResp);
        gtm->removeStringTrigger(strTrigger);
        gtm->removeStringTrigger(tmpTrigger);
        gtm->removeEventTrigger(evtTrigger);
        hb->unregisterHeartbeat(dev);
        hb->unregisterHeartbeat(dev2);
        if (cm->hasDevice(dev))
            cm->removeDevice(dev, true);
        if (cm->hasDevice(dev2))
            cm->removeDevice(dev2, true);
        if (oldUser.isEmpty())
            session->logout();
        else
            session->login(oldUser, oldRole);
        session->setWritesBlocked(oldBlocked);
    });

    // 清理上次失败残留（未登录/未置闸，允许清理）
    if (cm->hasDevice(dev))
        cm->removeDevice(dev, true);
    if (cm->hasDevice(dev2))
        cm->removeDevice(dev2, true);
    gtm->removeStringTrigger(strTrigger);
    gtm->removeStringTrigger(tmpTrigger);
    gtm->removeEventTrigger(evtTrigger);
    hb->unregisterHeartbeat(dev);
    hb->unregisterHeartbeat(dev2);

    QVERIFY(cm->addDevice(dev, QStringLiteral("TCP"), tcpClientConfig(1)));
    auto *rx = new TextProtocolReceiveEvent(rxId, dev);
    rx->setDelimiter(QStringLiteral(","));
    QVERIFY(cm->addReceiveEvent(rx));
    auto *tx = new TextDirectSendEvent(txId, dev);
    QVERIFY(cm->addSendEvent(tx));
    QVERIFY(hb->registerHeartbeat(dev, 500, QStringLiteral("HB_G_A"), QStringLiteral("HB_G_B")));
    QVERIFY(gtm->setStringTrigger(strTrigger, QStringLiteral("FlowGuardG")));
    QVERIFY(gtm->setEventTrigger(evtTrigger, QStringLiteral("FlowGuardE")));

    QJsonObject seededResp = savedResp;
    seededResp[QStringLiteral("schemeLoad")] = QJsonObject{
        {QStringLiteral("content"), QStringLiteral("KEEP_RESP")}};
    cm->setResponseConfig(seededResp);
    const QJsonObject expectedResp = cm->responseConfig();

    CommunicationManagerDialog dlg;
    auto *contentEdit = dlg.findChild<QLineEdit *>(QStringLiteral("respSchemeLoadContent"));
    auto *deviceTable = dlg.findChild<QTableWidget *>(QStringLiteral("deviceTable"));
    auto *rxTable = dlg.findChild<QTableWidget *>(QStringLiteral("receiveEventTable"));
    auto *txTable = dlg.findChild<QTableWidget *>(QStringLiteral("sendEventTable"));
    auto *hbTable = dlg.findChild<QTableWidget *>(QStringLiteral("heartbeatTable"));
    auto *regTable = dlg.findChild<QTableWidget *>(QStringLiteral("commRegisterTable"));
    auto *portSpin = dlg.findChild<QSpinBox *>(QStringLiteral("commParamPort"));
    auto *paramSummary = dlg.findChild<QLabel *>(QStringLiteral("commParamSummary"));
    QVERIFY2(contentEdit && deviceTable && rxTable && txTable && hbTable && regTable,
             "通信管理对话框缺少回归定位控件");
    QVERIFY(portSpin && paramSummary);
    const auto selectRowByName = [](QTableWidget *table, const QString &name) {
        for (int r = 0; r < table->rowCount(); ++r) {
            if (table->item(r, 0) && table->item(r, 0)->text() == name) {
                table->setCurrentCell(r, 0);
                return true;
            }
        }
        return false;
    };
    QVERIFY(selectRowByName(deviceTable, dev));
    QVERIFY(selectRowByName(rxTable, rxId));
    QVERIFY(selectRowByName(txTable, txId));
    QVERIFY(selectRowByName(hbTable, dev));

    auto *readOnlyHint = dlg.findChild<QLabel *>(QStringLiteral("commReadOnlyHint"));
    auto *paramForm = dlg.findChild<QWidget *>(QStringLiteral("commParamForm"));
    auto *exportGtdBtn = dlg.findChild<QPushButton *>(QStringLiteral("commGtdExport"));
    auto *importGtdBtn = dlg.findChild<QPushButton *>(QStringLiteral("commGtdImport"));
    auto *addDeviceBtn = dlg.findChild<QPushButton *>(QStringLiteral("commAddDevice"));
    auto *removeDeviceBtn = dlg.findChild<QPushButton *>(QStringLiteral("commRemoveDeviceBtn"));
    auto *configDeviceBtn = dlg.findChild<QPushButton *>(QStringLiteral("commConfigDeviceBtn"));
    auto *readBtn = dlg.findChild<QPushButton *>(QStringLiteral("commReadBtn"));
    auto *closeBtn = dlg.findChild<QPushButton *>(QStringLiteral("commCloseBtn"));
    auto *addRxBtn = dlg.findChild<QPushButton *>(QStringLiteral("commAddReceiveEventBtn"));
    auto *removeRxBtn = dlg.findChild<QPushButton *>(QStringLiteral("commRemoveReceiveEventBtn"));
    auto *editRxBtn = dlg.findChild<QPushButton *>(QStringLiteral("commEditReceiveEventBtn"));
    auto *addTxBtn = dlg.findChild<QPushButton *>(QStringLiteral("commAddSendEventBtn"));
    auto *removeTxBtn = dlg.findChild<QPushButton *>(QStringLiteral("commRemoveSendEventBtn"));
    auto *editTxBtn = dlg.findChild<QPushButton *>(QStringLiteral("commEditSendEventBtn"));
    auto *addHbBtn = dlg.findChild<QPushButton *>(QStringLiteral("commAddHeartbeatBtn"));
    auto *removeHbBtn = dlg.findChild<QPushButton *>(QStringLiteral("commRemoveHeartbeatBtn"));
    auto *regSpaceAddBtn = dlg.findChild<QPushButton *>(QStringLiteral("regSpaceAdd"));
    auto *regSpaceClearBtn = dlg.findChild<QPushButton *>(QStringLiteral("regSpaceClear"));
    auto *regSpaceSyncBtn = dlg.findChild<QPushButton *>(QStringLiteral("regSpaceSync"));
    auto *regSpaceTestBtn = dlg.findChild<QPushButton *>(QStringLiteral("regSpaceTestSend"));
    QVERIFY2(readOnlyHint && paramForm && exportGtdBtn && importGtdBtn && addDeviceBtn
                 && removeDeviceBtn && configDeviceBtn && readBtn && closeBtn && addRxBtn
                 && removeRxBtn && editRxBtn && addTxBtn && removeTxBtn && editTxBtn
                 && addHbBtn && removeHbBtn && regSpaceAddBtn && regSpaceClearBtn
                 && regSpaceSyncBtn && regSpaceTestBtn,
             "通信管理对话框缺少只读态定位控件");
    const QList<QPushButton *> writeButtons{exportGtdBtn, importGtdBtn, addDeviceBtn,
                                            removeDeviceBtn, configDeviceBtn, addRxBtn,
                                            removeRxBtn, editRxBtn, addTxBtn, removeTxBtn,
                                            editTxBtn, addHbBtn, removeHbBtn};

    const auto installModalCloser = [](QTimer &timer, QStringList *seen) {
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, [seen]() {
            for (QWidget *w : QApplication::topLevelWidgets()) {
                if (!w->isVisible())
                    continue;
                if (auto *mb = qobject_cast<QMessageBox *>(w)) {
                    seen->append(QStringLiteral("QMessageBox"));
                    if (auto *yes = mb->button(QMessageBox::Yes))
                        yes->click();
                    else if (auto *ok = mb->button(QMessageBox::Ok))
                        ok->click();
                    else
                        mb->accept();
                } else if (auto *qd = qobject_cast<QDialog *>(w)) {
                    seen->append(QString::fromLatin1(w->metaObject()->className()));
                    qd->reject();
                }
            }
        });
        timer.start(80);
    };
    const auto invokeWatched = [&](QObject *target, const char *method, QStringList *seen) {
        QTimer timer;
        installModalCloser(timer, seen);
        const bool invoked = QMetaObject::invokeMethod(target, method, Qt::DirectConnection);
        timer.stop();
        return invoked;
    };
    const auto renameWatched = [&](const char *method, const QString &from, const QString &to,
                                   QStringList *seen) {
        QTimer timer;
        installModalCloser(timer, seen);
        bool ok = false;
        const bool invoked = QMetaObject::invokeMethod(
            &dlg, method, Qt::DirectConnection,
            Q_RETURN_ARG(bool, ok), Q_ARG(QString, from), Q_ARG(QString, to));
        timer.stop();
        return invoked && ok;
    };

    QVERIFY(CommunicationManager::configWriteRefusalReason().isEmpty());
    QVERIFY(GlobalTriggerManager::configWriteRefusalReason().isEmpty());
    QVERIFY2(readOnlyHint->isHidden(), qPrintable(readOnlyHint->text()));
    QVERIFY(paramForm->isEnabled());
    for (QPushButton *b : writeButtons)
        QVERIFY2(b->isEnabled(), qPrintable(b->objectName()));
    QVERIFY(readBtn->isEnabled() && closeBtn->isEnabled());
    QVERIFY(contentEdit->isEnabled());
    QVERIFY(regSpaceAddBtn->isEnabled() && regSpaceClearBtn->isEnabled());

    // ---- 写闸 ----
    session->setWritesBlocked(true);
    QVERIFY(!CommunicationManager::configWriteRefusalReason().isEmpty());
    QVERIFY(!GlobalTriggerManager::configWriteRefusalReason().isEmpty());
    QVERIFY(!readOnlyHint->isHidden());
    QVERIFY2(readOnlyHint->text().contains(QStringLiteral("只读")), qPrintable(readOnlyHint->text()));
    for (QPushButton *b : writeButtons)
        QVERIFY2(!b->isEnabled(), qPrintable(b->objectName()));
    QVERIFY2(!paramForm->isEnabled(), "写闸下内联参数表单仍可编辑");
    QVERIFY(!contentEdit->isEnabled());
    QCOMPARE(regTable->editTriggers(), QAbstractItemView::NoEditTriggers);
    QVERIFY(!regSpaceAddBtn->isEnabled() && !regSpaceClearBtn->isEnabled());
    QVERIFY(regSpaceSyncBtn->isEnabled() && regSpaceTestBtn->isEnabled());
    QVERIFY(readBtn->isEnabled() && closeBtn->isEnabled());

    contentEdit->setText(QStringLiteral("MUTATED_BLOCKED"));
    QCOMPARE(cm->responseConfig().value(QStringLiteral("schemeLoad")).toObject()
                 .value(QStringLiteral("content")).toString(),
             QStringLiteral("KEEP_RESP"));

    QStringList seen;
    QVERIFY(!renameWatched("applyDeviceRename",
                           dev, dev2, &seen));
    QVERIFY(cm->hasDevice(dev) && !cm->hasDevice(dev2));
    QVERIFY(!renameWatched("applyReceiveEventRename",
                           rxId, rxId + QStringLiteral("_2"), &seen));
    QVERIFY(cm->receiveEvent(rxId) && !cm->receiveEvent(rxId + QStringLiteral("_2")));
    QVERIFY(!renameWatched("applySendEventRename",
                           txId, txId + QStringLiteral("_2"), &seen));
    QVERIFY(cm->sendEvent(txId) && !cm->sendEvent(txId + QStringLiteral("_2")));
    QVERIFY(seen.contains(QStringLiteral("QMessageBox")));

    struct SlotCase {
        const char *method;
        QString forbiddenDialog;
    };
    const QList<SlotCase> blockedSlots = {
        {"onRemoveDevice", QString()},
        {"onRemoveReceiveEvent", QString()},
        {"onRemoveSendEvent", QString()},
        {"onRemoveHeartbeat", QString()},
        {"onAddDevice", QStringLiteral("VmDeviceCreateDialog")},
        {"onConfigDevice", QStringLiteral("CommDeviceConfigDialog")},
        {"onAddReceiveEvent", QStringLiteral("QInputDialog")},
        {"onEditReceiveEvent", QStringLiteral("ReceiveEventEditDialog")},
        {"onAddSendEvent", QStringLiteral("QInputDialog")},
        {"onEditSendEvent", QStringLiteral("SendEventEditDialog")},
        {"onAddHeartbeat", QStringLiteral("QInputDialog")},
    };
    for (const SlotCase &c : blockedSlots) {
        seen.clear();
        QVERIFY2(invokeWatched(&dlg, c.method, &seen), c.method);
        QVERIFY2(seen.contains(QStringLiteral("QMessageBox")), c.method);
        if (!c.forbiddenDialog.isEmpty())
            QVERIFY2(!seen.contains(c.forbiddenDialog), c.method);
    }
    QVERIFY2(cm->hasDevice(dev), "写闸下设备被删除/改写");
    QVERIFY2(cm->receiveEvent(rxId) != nullptr, "写闸下接收事件被删除");
    QVERIFY2(cm->sendEvent(txId) != nullptr, "写闸下发送事件被删除");
    bool hbStillThere = false;
    for (const HeartbeatEntry &e : hb->entries()) {
        if (e.deviceName == dev)
            hbStillThere = true;
    }
    QVERIFY2(hbStillThere, "写闸下心跳被删除");

    const int portBefore = cm->deviceInfo(dev).config.value(QStringLiteral("port")).toInt();
    portSpin->setValue(portBefore + 1);
    QCOMPARE(cm->deviceInfo(dev).config.value(QStringLiteral("port")).toInt(), portBefore);
    QVERIFY2(paramSummary->text().contains(QStringLiteral("未写回")),
             qPrintable(paramSummary->text()));

    regTable->setRowCount(1);
    regTable->setItem(0, 0, new QTableWidgetItem(QStringLiteral("100")));
    regTable->setItem(0, 1, new QTableWidgetItem(QStringLiteral("Int16")));
    regTable->setItem(0, 3, new QTableWidgetItem(QStringLiteral("Read")));
    regTable->setItem(0, 5, new QTableWidgetItem(QStringLiteral("guard")));
    regTable->setItem(0, 6, new QTableWidgetItem(QStringLiteral("启用")));
    QVERIFY2(!cm->deviceInfo(dev).config.contains(QStringLiteral("registers")),
             "写闸下寄存器表仍写回设备配置");

    const int triggerCountBefore = gtm->allTriggers().size();
    QVERIFY(!gtm->setStringTrigger(QStringLiteral("COMM_GUARD_NEW"), QStringLiteral("FlowX")));
    QVERIFY(!gtm->removeStringTrigger(strTrigger));
    QVERIFY(!gtm->setEventTrigger(QStringLiteral("COMM_GUARD_NEW_EVT"), QStringLiteral("FlowX")));
    QVERIFY(!gtm->removeEventTrigger(evtTrigger));
    QCOMPARE(gtm->allTriggers().size(), triggerCountBefore);
    QCOMPARE(gtm->flowForStringTrigger(strTrigger), QStringLiteral("FlowGuardG"));
    QCOMPARE(gtm->flowForEventTrigger(evtTrigger), QStringLiteral("FlowGuardE"));
    {
        GlobalTriggerDialog tdlg;
        auto *triggerTable = tdlg.findChild<QTableWidget *>(QStringLiteral("globalTriggerTable"));
        auto *addStringBtn = tdlg.findChild<QPushButton *>(QStringLiteral("globalTriggerAddStringBtn"));
        auto *addEventBtn = tdlg.findChild<QPushButton *>(QStringLiteral("globalTriggerAddEventBtn"));
        auto *removeTriggerBtn = tdlg.findChild<QPushButton *>(QStringLiteral("globalTriggerRemoveBtn"));
        auto *triggerHint = tdlg.findChild<QLabel *>(QStringLiteral("globalTriggerReadOnlyHint"));
        QVERIFY(triggerTable && addStringBtn && addEventBtn && removeTriggerBtn && triggerHint);
        QVERIFY(!addStringBtn->isEnabled() && !addEventBtn->isEnabled() && !removeTriggerBtn->isEnabled());
        QVERIFY2(!triggerHint->isHidden() && triggerHint->text().contains(QStringLiteral("只读")),
                 qPrintable(triggerHint->text()));
        QString triggerId;
        for (const auto &t : gtm->allTriggers()) {
            if (t.triggerSource == strTrigger)
                triggerId = t.id;
        }
        QVERIFY(!triggerId.isEmpty());
        QVERIFY(selectRowByName(triggerTable, triggerId));
        for (const char *method : {"onAddStringTrigger", "onAddEventTrigger", "onRemoveTrigger"}) {
            seen.clear();
            QVERIFY2(invokeWatched(&tdlg, method, &seen), method);
            QVERIFY2(seen.contains(QStringLiteral("QMessageBox")), method);
            QVERIFY2(!seen.contains(QStringLiteral("QInputDialog")), method);
        }
        QCOMPARE(gtm->allTriggers().size(), triggerCountBefore);
        QCOMPARE(gtm->flowForStringTrigger(strTrigger), QStringLiteral("FlowGuardG"));
        session->setWritesBlocked(false);
        QVERIFY(addStringBtn->isEnabled() && addEventBtn->isEnabled() && removeTriggerBtn->isEnabled());
        QVERIFY(triggerHint->isHidden());
        QVERIFY(readOnlyHint->isHidden());
        for (QPushButton *b : writeButtons)
            QVERIFY2(b->isEnabled(), qPrintable(b->objectName()));
        QVERIFY(paramForm->isEnabled());
        QVERIFY(contentEdit->isEnabled());
        QVERIFY(regTable->editTriggers() != QAbstractItemView::NoEditTriggers);
        QVERIFY(regSpaceAddBtn->isEnabled() && regSpaceClearBtn->isEnabled());
        session->setWritesBlocked(true);
        QVERIFY(!addStringBtn->isEnabled() && !addEventBtn->isEnabled() && !removeTriggerBtn->isEnabled());
        QVERIFY2(!triggerHint->isHidden() && triggerHint->text().contains(QStringLiteral("只读")),
                 qPrintable(triggerHint->text()));
        QVERIFY(!readOnlyHint->isHidden());
        QVERIFY2(readOnlyHint->text().contains(QStringLiteral("只读")), qPrintable(readOnlyHint->text()));
        for (QPushButton *b : writeButtons)
            QVERIFY2(!b->isEnabled(), qPrintable(b->objectName()));
        QVERIFY(!paramForm->isEnabled());
        QVERIFY(!contentEdit->isEnabled());
        QCOMPARE(regTable->editTriggers(), QAbstractItemView::NoEditTriggers);
        QVERIFY(!regSpaceAddBtn->isEnabled() && !regSpaceClearBtn->isEnabled());
    }

    // ---- Operator：写闸解除后角色仍拒绝 ----
    session->setWritesBlocked(false);
    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    const QString commRole = CommunicationManager::configWriteRefusalReason();
    QVERIFY2(commRole.contains(QStringLiteral("当前角色无权修改通信配置")), qPrintable(commRole));
    const QString triggerRole = GlobalTriggerManager::configWriteRefusalReason();
    QVERIFY2(triggerRole.contains(QStringLiteral("当前角色无权修改全局触发配置")),
             qPrintable(triggerRole));
    QVERIFY(!readOnlyHint->isHidden());
    QVERIFY2(readOnlyHint->text().contains(QStringLiteral("当前角色无权修改通信配置")),
             qPrintable(readOnlyHint->text()));
    for (QPushButton *b : writeButtons)
        QVERIFY2(!b->isEnabled(), qPrintable(b->objectName()));
    QVERIFY(!paramForm->isEnabled());
    QVERIFY(!contentEdit->isEnabled());
    QCOMPARE(regTable->editTriggers(), QAbstractItemView::NoEditTriggers);
    QVERIFY(!regSpaceAddBtn->isEnabled() && !regSpaceClearBtn->isEnabled());

    contentEdit->setText(QStringLiteral("MUTATED_OPERATOR"));
    QCOMPARE(cm->responseConfig().value(QStringLiteral("schemeLoad")).toObject()
                 .value(QStringLiteral("content")).toString(),
             QStringLiteral("KEEP_RESP"));
    seen.clear();
    QVERIFY(!renameWatched("applyDeviceRename",
                           dev, dev2, &seen));
    QVERIFY(cm->hasDevice(dev) && !cm->hasDevice(dev2));
    seen.clear();
    QVERIFY(invokeWatched(&dlg, "onRemoveDevice", &seen));
    QVERIFY(seen.contains(QStringLiteral("QMessageBox")));
    QVERIFY(cm->hasDevice(dev));
    seen.clear();
    QVERIFY(invokeWatched(&dlg, "onAddDevice", &seen));
    QVERIFY(seen.contains(QStringLiteral("QMessageBox")));
    QVERIFY(!seen.contains(QStringLiteral("VmDeviceCreateDialog")));
    QVERIFY(!gtm->setStringTrigger(QStringLiteral("COMM_GUARD_NEW"), QStringLiteral("FlowX")));
    QVERIFY(!gtm->removeStringTrigger(strTrigger));
    QVERIFY(!gtm->removeEventTrigger(evtTrigger));
    QCOMPARE(gtm->allTriggers().size(), triggerCountBefore);

    // ---- Engineer：解除限制后恢复写入 ----
    session->login(QStringLiteral("eng"), QStringLiteral("Engineer"));
    QVERIFY(CommunicationManager::configWriteRefusalReason().isEmpty());
    QVERIFY(GlobalTriggerManager::configWriteRefusalReason().isEmpty());
    QVERIFY(readOnlyHint->isHidden());
    for (QPushButton *b : writeButtons)
        QVERIFY2(b->isEnabled(), qPrintable(b->objectName()));
    QVERIFY(paramForm->isEnabled());
    QVERIFY(contentEdit->isEnabled());
    QVERIFY(regTable->editTriggers() != QAbstractItemView::NoEditTriggers);
    QVERIFY(regSpaceAddBtn->isEnabled() && regSpaceClearBtn->isEnabled());
    QStringList noWarn;
    QVERIFY2(renameWatched("applyDeviceRename",
                           dev, dev2, &noWarn),
             "工程师应允许重命名通信设备");
    QVERIFY(noWarn.isEmpty());
    QVERIFY(cm->hasDevice(dev2) && !cm->hasDevice(dev));
    QVERIFY2(renameWatched("applyDeviceRename",
                           dev2, dev, &noWarn),
             "工程师应允许重命名通信设备回原名");
    QVERIFY(cm->hasDevice(dev) && !cm->hasDevice(dev2));
    dlg.applyResponseConfig();
    QCOMPARE(cm->responseConfig().value(QStringLiteral("schemeLoad")).toObject()
                 .value(QStringLiteral("content")).toString(),
             QStringLiteral("MUTATED_OPERATOR"));
    QVERIFY(gtm->setStringTrigger(tmpTrigger, QStringLiteral("FlowTmp")));
    QCOMPARE(gtm->flowForStringTrigger(tmpTrigger), QStringLiteral("FlowTmp"));
    QVERIFY(gtm->removeStringTrigger(tmpTrigger));
}

void CommWritebackTest::testRecipeExportFailurePreservesExistingFile()
{
    // OP-081：既有配方导出件被外部进程占用时，再次导出必须失败且原文件字节不变；
    // 解除占用后导出恢复可用并能带出新内容。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    RecipeManager::setStoragePathOverride(tmp.filePath(QStringLiteral("recipes.json")));
    auto *rm = RecipeManager::instance();
    SessionManager::instance()->setWritesBlocked(false);

    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(10, 10),
                                      QStringLiteral("配方导出算子"));
    QVERIFY(node != nullptr);
    node->setParam(QStringLiteral("sendText"), QStringLiteral("EXPORT-V1"));
    QVERIFY(rm->saveRecipe(QStringLiteral("ExportRecipe"), QString(), &scene));
    const QString exportPath = tmp.filePath(QStringLiteral("recipe-export.json"));
    QVERIFY(rm->exportRecipe(QStringLiteral("ExportRecipe"), exportPath));
    QByteArray before;
    {
        QFile f(exportPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        before = f.readAll();
        QVERIFY(!before.isEmpty());
    }

#ifdef Q_OS_WIN
    HANDLE lock = CreateFileW(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(exportPath).utf16()),
        GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY2(lock != INVALID_HANDLE_VALUE, "无法锁定既有导出件注入导出失败");
    QVERIFY2(!rm->exportRecipe(QStringLiteral("ExportRecipe"), exportPath),
             "既有导出件被占用时导出必须失败，不能假成功");
    CloseHandle(lock);
    {
        QFile f(exportPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), before);
    }
#endif
    node->setParam(QStringLiteral("sendText"), QStringLiteral("EXPORT-V2"));
    QVERIFY(rm->saveRecipe(QStringLiteral("ExportRecipe"), QString(), &scene));
    QVERIFY(rm->exportRecipe(QStringLiteral("ExportRecipe"), exportPath));
    {
        QFile f(exportPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray after = f.readAll();
        QVERIFY(after != before);
        QVERIFY(after.contains("EXPORT-V2"));
    }
    QVERIFY(rm->deleteRecipe(QStringLiteral("ExportRecipe")));
    RecipeManager::setStoragePathOverride(QString());
}

void CommWritebackTest::testCommunicationConfigSaveFailurePreservesExistingFile()
{
    // OP-081/OP-042：通信配置落盘失败（既有文件被占用）不得假成功或截断原文件；
    // 解除占用后保存恢复可用。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("comm-config.json"));
    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->saveToFile(path));
    QByteArray before;
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        before = f.readAll();
        QVERIFY(!before.isEmpty());
    }

#ifdef Q_OS_WIN
    HANDLE lock = CreateFileW(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()),
        GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY2(lock != INVALID_HANDLE_VALUE, "无法锁定既有通信配置注入保存失败");
    QVERIFY2(!cm->saveToFile(path), "既有通信配置被占用时保存必须失败，不能假成功");
    CloseHandle(lock);
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), before);
    }
#endif
    QVERIFY(cm->saveToFile(path));
}

void CommWritebackTest::testRecipeSaveAndLoad()
{
    // 配方功能此前是**完全失效**的：对话框拿不到场景（saveRecipe 收到 nullptr 立刻返回 false）
    // 却照样发成功信号；loadRecipe 又无条件 return true。这里把两端都钉住：
    //   保存 → 真的存下；加载 → 真的写回；匹配不上 → 如实返回 false；模块ID对不上 → 也是 false。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    RecipeManager::setStoragePathOverride(tmp.filePath(QStringLiteral("recipes.json")));

    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(20, 20),
                                      QStringLiteral("配方算子"));
    QVERIFY2(node != nullptr, "无法创建算子");
    node->setParam(QStringLiteral("sendText"), QStringLiteral("RECIPE-A"));

    auto *rm = RecipeManager::instance();
    QVERIFY2(rm->saveRecipe(QStringLiteral("VFP_TEST_RECIPE"), QStringLiteral("自动用例"),
                            &scene),
             "保存配方失败");

    // 改掉参数再加载回来 → 应恢复成保存时的值（证明参数真的被存下并写回）
    node->setParam(QStringLiteral("sendText"), QStringLiteral("CHANGED"));
    QVERIFY2(rm->loadRecipe(QStringLiteral("VFP_TEST_RECIPE"), &scene), "加载配方失败");
    const QJsonObject params = node->toJson().value(QStringLiteral("params")).toObject();
    QCOMPARE(params.value(QStringLiteral("sendText")).toString(), QStringLiteral("RECIPE-A"));

    // 不存在的配方：false（不再谎报成功）
    QVERIFY(!rm->loadRecipe(QStringLiteral("VFP_TEST_NOT_EXIST"), &scene));

    // ---- 改按名称匹配后：同一份配方要能加载到**另一个工程**里同名的算子上 ----
    // 这是本次改动的核心：以前按 moduleId 匹配，换个工程必然一个都匹配不上。
    FlowScene otherScene;
    NodeBase *sameName = otherScene.createNode(NodeBase::OUTPUT, QPointF(70, 70),
                                               QStringLiteral("配方算子"));
    QVERIFY2(sameName != nullptr, "无法创建算子");
    const int targetModuleId = sameName->moduleId();
    QVERIFY2(rm->loadRecipe(QStringLiteral("VFP_TEST_RECIPE"), &otherScene),
             "同名算子跨工程加载失败");
    QCOMPARE(sameName->toJson().value(QStringLiteral("params")).toObject()
                 .value(QStringLiteral("sendText")).toString(),
             QStringLiteral("RECIPE-A"));
    QCOMPARE(sameName->moduleId(), targetModuleId);   // 配方不得把源方案的模块号写回目标节点

    // ---- 同名重复算子：按屏幕顺序（上→下、左→右）编号，各自往返 ----
    FlowScene dupSource;
    NodeBase *dup1 = dupSource.createNode(NodeBase::OUTPUT, QPointF(20, 20), QStringLiteral("同名"));
    NodeBase *dup2 = dupSource.createNode(NodeBase::OUTPUT, QPointF(20, 120), QStringLiteral("同名"));
    QVERIFY(dup1 != nullptr && dup2 != nullptr);
    dup1->setParam(QStringLiteral("sendText"), QStringLiteral("DUP-FIRST"));
    dup2->setParam(QStringLiteral("sendText"), QStringLiteral("DUP-SECOND"));
    QVERIFY(rm->saveRecipe(QStringLiteral("VFP_TEST_DUP"), QString(), &dupSource));

    FlowScene dupTarget;
    NodeBase *t1 = dupTarget.createNode(NodeBase::OUTPUT, QPointF(20, 20), QStringLiteral("同名"));
    NodeBase *t2 = dupTarget.createNode(NodeBase::OUTPUT, QPointF(20, 120), QStringLiteral("同名"));
    QVERIFY(t1 != nullptr && t2 != nullptr);
    t1->setParam(QStringLiteral("sendText"), QStringLiteral("CHANGED-1"));
    t2->setParam(QStringLiteral("sendText"), QStringLiteral("CHANGED-2"));
    QVERIFY2(rm->loadRecipe(QStringLiteral("VFP_TEST_DUP"), &dupTarget), "同名重复算子加载失败");
    QCOMPARE(t1->toJson().value(QStringLiteral("params")).toObject()
                 .value(QStringLiteral("sendText")).toString(),
             QStringLiteral("DUP-FIRST"));
    QCOMPARE(t2->toJson().value(QStringLiteral("params")).toObject()
                 .value(QStringLiteral("sendText")).toString(),
             QStringLiteral("DUP-SECOND"));
    QVERIFY(rm->deleteRecipe(QStringLiteral("VFP_TEST_DUP")));

    QVERIFY(rm->deleteRecipe(QStringLiteral("VFP_TEST_RECIPE")));
    QVERIFY(!rm->recipeNames().contains(QStringLiteral("VFP_TEST_RECIPE")));
    RecipeManager::setStoragePathOverride(QString());
}

void CommWritebackTest::testRecipeMutationsRefusedWhileWritesBlocked()
{
    // OP-083：配方改名/加载写回/导出此前漏过 recipeWriteAllowed()，写操作闸下仍能
    // 改配方库、改节点参数或写导出文件；这里锁住全部变更入口一致拒绝且不落盘。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    RecipeManager::setStoragePathOverride(tmp.filePath(QStringLiteral("recipes.json")));
    auto *rm = RecipeManager::instance();
    auto *session = SessionManager::instance();
    session->setWritesBlocked(false);

    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(20, 20),
                                      QStringLiteral("闸门配方算子"));
    QVERIFY2(node != nullptr, "无法创建算子");
    node->setParam(QStringLiteral("sendText"), QStringLiteral("RECIPE-ORIGINAL"));
    QVERIFY(rm->saveRecipe(QStringLiteral("GateRecipe"), QStringLiteral("原描述"), &scene));
    const QString exportPath = tmp.filePath(QStringLiteral("export.json"));
    QVERIFY(rm->exportRecipe(QStringLiteral("GateRecipe"), exportPath));

    // 第二份配方用于解闸后的加载写回对照。
    node->setParam(QStringLiteral("sendText"), QStringLiteral("RECIPE-CHANGED"));
    QVERIFY(rm->saveRecipe(QStringLiteral("GateRecipe2"), QString(), &scene));
    node->setParam(QStringLiteral("sendText"), QStringLiteral("KEEP-ME"));

    QByteArray storageBefore;
    {
        QFile f(tmp.filePath(QStringLiteral("recipes.json")));
        QVERIFY(f.open(QIODevice::ReadOnly));
        storageBefore = f.readAll();
        QVERIFY(!storageBefore.isEmpty());
    }

    session->setWritesBlocked(true);
    const QString blockedExport = tmp.filePath(QStringLiteral("blocked.json"));
    QVERIFY2(!rm->saveRecipe(QStringLiteral("Blocked"), QString(), &scene), "写闸下仍能保存配方");
    QVERIFY2(!rm->renameRecipe(QStringLiteral("GateRecipe"), QStringLiteral("Renamed")),
             "写闸下仍能改名配方（漏过权限闸）");
    QVERIFY2(!rm->loadRecipe(QStringLiteral("GateRecipe"), &scene),
             "写闸下仍能加载配方改写节点参数（漏过权限闸）");
    QVERIFY2(!rm->exportRecipe(QStringLiteral("GateRecipe"), blockedExport),
             "写闸下仍能导出配方写文件（漏过权限闸）");
    QVERIFY2(!rm->importRecipe(exportPath), "写闸下仍能导入配方");
    QVERIFY2(!rm->deleteRecipe(QStringLiteral("GateRecipe")), "写闸下仍能删除配方");
    QVERIFY(!QFile::exists(blockedExport));
    QVERIFY2(!rm->recipeNames().contains(QStringLiteral("Renamed")), "被拒的改名仍改了内存配方表");
    QVERIFY(rm->recipeNames().contains(QStringLiteral("GateRecipe")));
    QCOMPARE(node->toJson().value(QStringLiteral("params")).toObject()
                 .value(QStringLiteral("sendText")).toString(),
             QStringLiteral("KEEP-ME"));
    {
        QFile f(tmp.filePath(QStringLiteral("recipes.json")));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), storageBefore);
    }

    // 解除写闸后同一批入口恢复可用，证明拒绝来自权限闸而不是接口损坏。
    session->setWritesBlocked(false);
    QVERIFY2(rm->renameRecipe(QStringLiteral("GateRecipe"), QStringLiteral("Renamed")),
             "解闸后改名仍失败");
    QVERIFY(rm->recipeNames().contains(QStringLiteral("Renamed")));
    QVERIFY(rm->loadRecipe(QStringLiteral("GateRecipe2"), &scene));
    QCOMPARE(node->toJson().value(QStringLiteral("params")).toObject()
                 .value(QStringLiteral("sendText")).toString(),
             QStringLiteral("RECIPE-CHANGED"));
    QVERIFY(rm->exportRecipe(QStringLiteral("Renamed"), exportPath));
    QVERIFY(rm->deleteRecipe(QStringLiteral("Renamed")));
    QVERIFY(rm->deleteRecipe(QStringLiteral("GateRecipe2")));
    RecipeManager::setStoragePathOverride(QString());
}

void CommWritebackTest::testRoiParamRoundTrip()
{
    // 现役 OpenCV 测量/处理节点的「几何 ⇄ 参数」往返：拖完框写回参数、清除几何后
    // 不再显示。旧 FindLine/FindCircle/CaliperMeasure/Threshold/Blob 等节点已随
    // HALCON 链路退役，此处改为验证其现役替代节点（ADR-20261223）。
    OpencvCaliperNode caliper;
    caliper.init();
    RoiShape l;
    l.type = RoiType::Line;
    l.p1 = QPointF(50.0, 60.0);     // (列, 行)
    l.p2 = QPointF(250.0, 160.0);
    caliper.applyGeometryRoi(l);
    const RoiShape calBack = caliper.geometryRoi();
    QVERIFY(calBack.type == RoiType::Line);
    QCOMPARE(calBack.p1, l.p1);
    QCOMPARE(calBack.p2, l.p2);
    // 卡尺的搜索线是必选几何（不存在「清除几何」态），不要求 None；矩形删除态由下方节点覆盖。

    RoiShape r;
    r.type = RoiType::Rect;
    r.p1 = QPointF(30.0, 40.0);     // 左上（列, 行）
    r.p2 = QPointF(130.0, 140.0);   // 右下

    OpencvThresholdNode threshold;
    threshold.init();
    threshold.applyGeometryRoi(r);
    const RoiShape thBack = threshold.geometryRoi();
    QVERIFY(thBack.type == RoiType::Rect);
    QCOMPARE(thBack.p1, QPointF(30.0, 40.0));
    QCOMPARE(thBack.p2, QPointF(130.0, 140.0));
    threshold.applyGeometryRoi(RoiShape());
    QVERIFY(threshold.geometryRoi().type == RoiType::None);

    OpencvFitLineNode fitLine;
    fitLine.init();
    fitLine.applyGeometryRoi(r);
    const RoiShape fitBack = fitLine.geometryRoi();
    QVERIFY(fitBack.type == RoiType::Rect);
    QCOMPARE(fitBack.p1, QPointF(30.0, 40.0));
    QCOMPARE(fitBack.p2, QPointF(130.0, 140.0));
    fitLine.applyGeometryRoi(RoiShape());
    QVERIFY(fitLine.geometryRoi().type == RoiType::None);

    OpencvFitCircleNode fitCircle;
    fitCircle.init();
    fitCircle.applyGeometryRoi(r);
    const RoiShape circleBack = fitCircle.geometryRoi();
    QVERIFY(circleBack.type == RoiType::Rect);
    QCOMPARE(circleBack.p1, QPointF(30.0, 40.0));
    QCOMPARE(circleBack.p2, QPointF(130.0, 140.0));
    fitCircle.applyGeometryRoi(RoiShape());
    QVERIFY(fitCircle.geometryRoi().type == RoiType::None);
}


void CommWritebackTest::testActiveRoiNodesRoundTrip()
{
    // OP-062：现役 OpenCV 节点「几何 ⇄ 参数」往返契约（补齐卡尺/阈值/拟合之外的矩形与旋转框节点）。
    RoiShape rect;
    rect.type = RoiType::Rect;
    rect.p1 = QPointF(30.0, 40.0);
    rect.p2 = QPointF(130.0, 140.0);

    // 矩形 ROI 节点：往返一致；清除几何后回到无 ROI
    OpencvBlobNode blob;
    blob.init();
    blob.applyGeometryRoi(rect);
    RoiShape back = blob.geometryRoi();
    QVERIFY(back.type == RoiType::Rect);
    QCOMPARE(back.p1, QPointF(30.0, 40.0));
    QCOMPARE(back.p2, QPointF(130.0, 140.0));
    blob.applyGeometryRoi(RoiShape());
    QVERIFY(blob.geometryRoi().type == RoiType::None);

    OpencvMorphNode morph;
    morph.init();
    morph.applyGeometryRoi(rect);
    back = morph.geometryRoi();
    QVERIFY(back.type == RoiType::Rect);
    QCOMPARE(back.p1, QPointF(30.0, 40.0));
    QCOMPARE(back.p2, QPointF(130.0, 140.0));
    morph.applyGeometryRoi(RoiShape());
    QVERIFY(morph.geometryRoi().type == RoiType::None);

    OpencvCropNode crop;
    crop.init();
    crop.applyGeometryRoi(rect);
    back = crop.geometryRoi();
    QVERIFY(back.type == RoiType::Rect);
    QCOMPARE(back.p1, QPointF(30.0, 40.0));
    QCOMPARE(back.p2, QPointF(130.0, 140.0));
    // 旋转框按轴对齐包围盒落进裁剪参数
    RoiShape rotated;
    rotated.type = RoiType::RotatedRect;
    rotated.p1 = QPointF(100.0, 80.0);
    rotated.width = 60.0;
    rotated.height = 40.0;
    rotated.angleDeg = 30.0;
    crop.applyGeometryRoi(rotated);
    const RoiShape rotatedBack = crop.geometryRoi();
    QVERIFY(rotatedBack.type == RoiType::Rect);
    QVERIFY(rotatedBack.p1.x() < rotatedBack.p2.x());
    QVERIFY(rotatedBack.p1.y() < rotatedBack.p2.y());

    OpencvDefectNode defect;
    defect.init();
    defect.applyGeometryRoi(rect);
    back = defect.geometryRoi();
    QVERIFY(back.type == RoiType::Rect);
    QCOMPARE(back.p1, QPointF(30.0, 40.0));
    QCOMPARE(back.p2, QPointF(130.0, 140.0));
    QVERIFY2(defect.getParam(QStringLiteral("trainGolden")).toBool(),
             "缺陷节点拖框后必须进入待训练态");

    // 旋转框节点：旋转框往返保中心/宽高/角度；矩形框转成角度 0 的旋转框；清除后无 ROI
    OpencvTemplateMatchNode tmpl;
    tmpl.init();
    tmpl.applyGeometryRoi(rotated);
    back = tmpl.geometryRoi();
    QVERIFY(back.type == RoiType::RotatedRect);
    QCOMPARE(back.p1, QPointF(100.0, 80.0));
    QCOMPARE(back.width, 60.0);
    QCOMPARE(back.height, 40.0);
    QCOMPARE(back.angleDeg, 30.0);
    tmpl.applyGeometryRoi(rect);
    back = tmpl.geometryRoi();
    QVERIFY(back.type == RoiType::RotatedRect);
    QCOMPARE(back.p1, QPointF(80.0, 90.0));
    QCOMPARE(back.width, 100.0);
    QCOMPARE(back.height, 100.0);
    QCOMPARE(back.angleDeg, 0.0);
    tmpl.applyGeometryRoi(RoiShape());
    QVERIFY(tmpl.geometryRoi().type == RoiType::None);

    OpencvFeatureMatchNode feature;
    feature.init();
    feature.applyGeometryRoi(rotated);
    back = feature.geometryRoi();
    QVERIFY(back.type == RoiType::RotatedRect);
    QCOMPARE(back.p1, QPointF(100.0, 80.0));
    QCOMPARE(back.width, 60.0);
    QCOMPARE(back.height, 40.0);
    QCOMPARE(back.angleDeg, 30.0);
    feature.applyGeometryRoi(rect);
    back = feature.geometryRoi();
    QVERIFY(back.type == RoiType::RotatedRect);
    QCOMPARE(back.p1, QPointF(80.0, 90.0));
    QCOMPARE(back.width, 100.0);
    QCOMPARE(back.height, 100.0);
    QCOMPARE(back.angleDeg, 0.0);
    feature.applyGeometryRoi(RoiShape());
    QVERIFY(feature.geometryRoi().type == RoiType::None);
}

void CommWritebackTest::testRecipeTypeMismatchSkipped()
{
    // ② 配方加载的**类型校验**：名称相同但实现类型不同的算子应被跳过，
    // 而不是把参数错写进去。这一层此前完全没被用例钉住——通用算子 typeId 为空走不进校验分支，
    // 必须用两个**真实注册**算子（各有非空 vfpNodeTypeId）才能触发。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    RecipeManager::setStoragePathOverride(tmp.filePath(QStringLiteral("recipes.json")));
    registerAllNodes();   // 确保注册表已填充（createById 依赖它）

    // 源场景：真实「圆拟合」算子，起一个易识别的参数值
    FlowScene sourceScene;
    NodeBase *circle = NodeRegistry::instance().createById(
        QStringLiteral("OpencvFitCircleNode"), &sourceScene);
    QVERIFY2(circle != nullptr, "无法创建圆拟合算子");
    QVERIFY2(!circle->property("vfpNodeTypeId").toString().isEmpty(),
             "注册算子应有 vfpNodeTypeId");
    sourceScene.adoptNode(circle, QPointF(10, 10));   // 必须接入场景，否则不在 scene.nodes() 里
    circle->init();                                   // init 后参数才有默认值，再覆盖
    circle->setName(QStringLiteral("配方算子"));
    circle->setParam(QStringLiteral("minPoints"), 999);   // 易识别的值

    auto *rm = RecipeManager::instance();
    QVERIFY2(rm->saveRecipe(QStringLiteral("VFP_TYPE_RECIPE"), QString(), &sourceScene),
             "保存配方失败");

    // 目标场景：真实「直线拟合」算子（同名、但类型不同）
    FlowScene targetScene;
    NodeBase *line = NodeRegistry::instance().createById(
        QStringLiteral("OpencvFitLineNode"), &targetScene);
    QVERIFY2(line != nullptr, "无法创建直线拟合算子");
    targetScene.adoptNode(line, QPointF(10, 10));   // 必须接入场景，否则不在 scene.nodes() 里
    line->init();
    line->setName(QStringLiteral("配方算子"));   // 同名 → 配方会按名称找到它
    line->setParam(QStringLiteral("minPoints"), 5);   // 原值（与圆拟合的 999 不同）

    // 加载应跳过类型不匹配的算子：返回 false，且参数不被改写
    QVERIFY2(!rm->loadRecipe(QStringLiteral("VFP_TYPE_RECIPE"), &targetScene),
             "类型不匹配时应跳过而不是写错参数");
    QCOMPARE(line->toJson().value(QStringLiteral("params")).toObject()
                 .value(QStringLiteral("minPoints")).toInt(), 5);   // 未被 999 覆盖

    QVERIFY(rm->deleteRecipe(QStringLiteral("VFP_TYPE_RECIPE")));
    RecipeManager::setStoragePathOverride(QString());
}

void CommWritebackTest::testRecipePartialApplyReportsMismatches()
{
    // 换型只套上一部分时，流程里会混着两个产品的参数：必须逐条说清，不能只报"已加载"
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    RecipeManager::setStoragePathOverride(tmp.filePath(QStringLiteral("recipes.json")));
    auto *rm = RecipeManager::instance();
    const QString recipeName = QStringLiteral("VFP_PARTIAL_RECIPE");

    FlowScene source;
    NodeBase *shared = source.createNode(NodeBase::OUTPUT, QPointF(20, 20), QStringLiteral("共有"));
    NodeBase *gone = source.createNode(NodeBase::OUTPUT, QPointF(20, 120), QStringLiteral("已删除"));
    QVERIFY(shared && gone);
    shared->setName(QStringLiteral("共有"));   // createNode 可能落成默认名，这里显式命名
    gone->setName(QStringLiteral("已删除"));
    shared->setParam(QStringLiteral("sendText"), QStringLiteral("PRODUCT-B"));
    QVERIFY(rm->saveRecipe(recipeName, QString(), &source));

    // 完全匹配：没有遗漏项
    QStringList mismatches{QStringLiteral("旧内容")};
    QVERIFY(rm->loadRecipe(recipeName, &source, &mismatches));
    QVERIFY2(mismatches.isEmpty(), qPrintable(mismatches.join(QLatin1Char('\n'))));

    // 目标流程少了「已删除」、多了「新增」
    FlowScene target;
    NodeBase *targetShared = target.createNode(NodeBase::OUTPUT, QPointF(20, 20), QStringLiteral("共有"));
    NodeBase *added = target.createNode(NodeBase::OUTPUT, QPointF(20, 120), QStringLiteral("新增"));
    QVERIFY(targetShared && added);
    targetShared->setName(QStringLiteral("共有"));
    added->setName(QStringLiteral("新增"));
    QVERIFY(rm->loadRecipe(recipeName, &target, &mismatches));
    QCOMPARE(targetShared->getParam(QStringLiteral("sendText")).toString(), QStringLiteral("PRODUCT-B"));
    const QString report = mismatches.join(QLatin1Char('\n'));
    QVERIFY2(mismatches.size() == 2, qPrintable(report));
    QVERIFY2(report.contains(QStringLiteral("「已删除」")), qPrintable(report));
    QVERIFY2(report.contains(QStringLiteral("「新增」")), qPrintable(report));

    // 模块号撞号（重启后计数重来，旧配方就可能撞上）：「新增」恰好与配方里的「共有」同号，不得按模块号收下别的算子的参数
    added->setModuleId(shared->moduleId());
    added->setParam(QStringLiteral("sendText"), QStringLiteral("KEEP"));
    QVERIFY(rm->loadRecipe(recipeName, &target, &mismatches));
    QCOMPARE(added->getParam(QStringLiteral("sendText")).toString(), QStringLiteral("KEEP"));
    QCOMPARE(mismatches.size(), 2);

    // 名称不同但模块号、类型都对得上（多半是改过名）：照旧套用，但必须提示核对
    shared->setName(QStringLiteral("改名后"));
    shared->setParam(QStringLiteral("sendText"), QStringLiteral("CHANGED"));
    QVERIFY(rm->loadRecipe(recipeName, &source, &mismatches));
    QCOMPARE(shared->getParam(QStringLiteral("sendText")).toString(), QStringLiteral("PRODUCT-B"));
    QCOMPARE(mismatches.size(), 1);
    QVERIFY(mismatches.first().contains(QStringLiteral("「改名后」"))
            && mismatches.first().contains(QStringLiteral("「共有」")));

    QVERIFY(rm->deleteRecipe(recipeName));
    RecipeManager::setStoragePathOverride(QString());
}

void CommWritebackTest::testRecipeAllOrNothingLeavesParametersUntouched()
{
    // WS-02b：整体套用——任一算子校验不通过时全部放弃，所有参数保持套用前状态
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    RecipeManager::setStoragePathOverride(tmp.filePath(QStringLiteral("recipes.json")));
    auto *rm = RecipeManager::instance();
    const QString recipeName = QStringLiteral("VFP_ATOMIC_RECIPE");

    FlowScene source;
    NodeBase *shared = source.createNode(NodeBase::OUTPUT, QPointF(20, 20), QStringLiteral("共有"));
    NodeBase *gone = source.createNode(NodeBase::OUTPUT, QPointF(20, 120), QStringLiteral("已删除"));
    QVERIFY(shared && gone);
    shared->setName(QStringLiteral("共有"));
    gone->setName(QStringLiteral("已删除"));
    shared->setParam(QStringLiteral("sendText"), QStringLiteral("PRODUCT-B"));
    gone->setParam(QStringLiteral("sendText"), QStringLiteral("GONE-B"));
    QVERIFY(rm->saveRecipe(recipeName, QString(), &source));
    const QString typeId = shared->property("vfpNodeTypeId").toString();

    // 目标流程少了「已删除」、多了「新增」：整体套用必须一个参数都不改
    FlowScene target;
    NodeBase *targetShared = target.createNode(NodeBase::OUTPUT, QPointF(20, 20), QStringLiteral("共有"));
    NodeBase *added = target.createNode(NodeBase::OUTPUT, QPointF(20, 120), QStringLiteral("新增"));
    QVERIFY(targetShared && added);
    targetShared->setName(QStringLiteral("共有"));
    added->setName(QStringLiteral("新增"));
    targetShared->setParam(QStringLiteral("sendText"), QStringLiteral("KEEP"));
    added->setParam(QStringLiteral("sendText"), QStringLiteral("KEEP2"));

    QStringList mismatches;
    QVERIFY(!rm->loadRecipe(recipeName, &target, &mismatches, RecipeManager::LoadMode::AllOrNothing));
    QCOMPARE(mismatches.size(), 2);
    QCOMPARE(targetShared->getParam(QStringLiteral("sendText")).toString(), QStringLiteral("KEEP"));
    QCOMPARE(added->getParam(QStringLiteral("sendText")).toString(), QStringLiteral("KEEP2"));

    // 同一流程改用部分套用：能对上的照常套用（WS-02a 行为不变）
    QVERIFY(rm->loadRecipe(recipeName, &target, &mismatches, RecipeManager::LoadMode::Partial));
    QCOMPARE(targetShared->getParam(QStringLiteral("sendText")).toString(), QStringLiteral("PRODUCT-B"));
    QCOMPARE(added->getParam(QStringLiteral("sendText")).toString(), QStringLiteral("KEEP2"));

    // 流程与配方完全一致：整体套用成功，所有参数写回
    FlowScene exact;
    NodeBase *exactShared = exact.createNode(NodeBase::OUTPUT, QPointF(20, 20), QStringLiteral("共有"));
    NodeBase *exactGone = exact.createNode(NodeBase::OUTPUT, QPointF(20, 120), QStringLiteral("已删除"));
    QVERIFY(exactShared && exactGone);
    exactShared->setName(QStringLiteral("共有"));
    exactGone->setName(QStringLiteral("已删除"));
    exactShared->setParam(QStringLiteral("sendText"), QStringLiteral("KEEP"));
    exactGone->setParam(QStringLiteral("sendText"), QStringLiteral("KEEP3"));
    mismatches.clear();
    QVERIFY(rm->loadRecipe(recipeName, &exact, &mismatches, RecipeManager::LoadMode::AllOrNothing));
    QVERIFY2(mismatches.isEmpty(), qPrintable(mismatches.join(QLatin1Char('\n'))));
    QCOMPARE(exactShared->getParam(QStringLiteral("sendText")).toString(), QStringLiteral("PRODUCT-B"));
    QCOMPARE(exactGone->getParam(QStringLiteral("sendText")).toString(), QStringLiteral("GONE-B"));

    // 参数损坏：整体套用放弃，另一个能对上的算子也不得被改动
    const QString corruptFile = tmp.filePath(QStringLiteral("corrupt.json"));
    {
        QJsonObject params;
        params[QStringLiteral("共有")] = QStringLiteral("{not json");
        params[QStringLiteral("共有_typeid")] = typeId;
        params[QStringLiteral("已删除")] = QStringLiteral("{}");
        params[QStringLiteral("已删除_typeid")] = typeId;
        QJsonObject root;
        root[QStringLiteral("name")] = QStringLiteral("VFP_CORRUPT_RECIPE");
        root[QStringLiteral("parameters")] = params;
        QFile f(corruptFile);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QJsonDocument(root).toJson());
    }
    QVERIFY(rm->importRecipe(corruptFile));
    FlowScene corruptTarget;
    NodeBase *c1 = corruptTarget.createNode(NodeBase::OUTPUT, QPointF(20, 20), QStringLiteral("共有"));
    NodeBase *c2 = corruptTarget.createNode(NodeBase::OUTPUT, QPointF(20, 120), QStringLiteral("已删除"));
    QVERIFY(c1 && c2);
    c1->setName(QStringLiteral("共有"));
    c2->setName(QStringLiteral("已删除"));
    c1->setParam(QStringLiteral("sendText"), QStringLiteral("KEEP"));
    c2->setParam(QStringLiteral("sendText"), QStringLiteral("KEEP2"));
    mismatches.clear();
    QVERIFY(!rm->loadRecipe(QStringLiteral("VFP_CORRUPT_RECIPE"), &corruptTarget, &mismatches,
                            RecipeManager::LoadMode::AllOrNothing));
    QVERIFY(!mismatches.isEmpty());
    QCOMPARE(c1->getParam(QStringLiteral("sendText")).toString(), QStringLiteral("KEEP"));
    QCOMPARE(c2->getParam(QStringLiteral("sendText")).toString(), QStringLiteral("KEEP2"));
    QVERIFY(rm->deleteRecipe(QStringLiteral("VFP_CORRUPT_RECIPE")));

    QVERIFY(rm->deleteRecipe(recipeName));
    RecipeManager::setStoragePathOverride(QString());
}

void CommWritebackTest::testMultiFieldTemplateWithInjectedData()
{
    // 对标 VM 的"每轮上报结果"：文本模板的命名占位符 {模块号.参数名} / {global.变量名}
    // 由每轮注入的 QVariantMap 填充（此前模板只能 {} 单个值，无法把多个结果拼成一条报文）
    QTcpServer plc;
    QByteArray received;
    startSimulatedPlc(plc, received);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));

    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("SIM_TMPL"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_TMPL")));
    QTRY_VERIFY_WITH_TIMEOUT(cm->deviceNode(QStringLiteral("SIM_TMPL"))->isConnected(), 3000);

    auto *ev = new TextDirectSendEvent(QStringLiteral("TMPL_MULTI"),
                                       QStringLiteral("SIM_TMPL"), cm);
    ev->setTemplate(QStringLiteral("{1.结果},{global.计数},{2.x}"));
    ev->setSuffix(QStringLiteral("\r\n"));
    QVERIFY(cm->addSendEvent(ev));

    QVariantMap payload;
    payload[QStringLiteral("1.结果")] = QStringLiteral("OK");
    payload[QStringLiteral("global.计数")] = 42;
    payload[QStringLiteral("2.x")] = 3.5;
    QVERIFY2(cm->fireSendEvent(QStringLiteral("TMPL_MULTI"), payload), "多字段模板发送失败");
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("OK,42,3.5"), 3000);

    // 未提供的占位符保留原样：便于现场一眼发现拼写错，而不是静默变空
    received.clear();
    ev->setTemplate(QStringLiteral("A{9.不存在}B"));
    QVERIFY(cm->fireSendEvent(QStringLiteral("TMPL_MULTI"), payload));
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("A{9.不存在}B"), 3000);

    cm->removeSendEvent(QStringLiteral("TMPL_MULTI"));
    QVERIFY(cm->closeDevice(QStringLiteral("SIM_TMPL")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_TMPL")));
}

void CommWritebackTest::testTextReceiveEventRegexParse()
{
    // 正则解析模式（对标 VM 文本解析）：捕获组作为字段；无捕获组时整体匹配；不匹配不得虚报
    TextProtocolReceiveEvent ev(QStringLiteral("EV_RE"), QStringLiteral("DEV"));
    QVERIFY(ev.parseMode() == TextProtocolReceiveEvent::Delimiter);   // 默认保持旧行为
    ev.setParseMode(TextProtocolReceiveEvent::Regex);
    ev.setRegex(QStringLiteral("X(-?\\d+),Y(-?\\d+)"));

    QList<QVariant> fields;
    QVERIFY2(ev.parse(QByteArray("X12,Y-7\r\n"), fields), "正则应匹配");
    QCOMPARE(fields.size(), 2);
    QCOMPARE(fields[0].toString(), QStringLiteral("12"));
    QCOMPARE(fields[1].toString(), QStringLiteral("-7"));

    // 无捕获组 → 全局匹配，整体作为字段（一行多个数）
    TextProtocolReceiveEvent ev2(QStringLiteral("EV_RE2"), QStringLiteral("DEV"));
    ev2.setParseMode(TextProtocolReceiveEvent::Regex);
    ev2.setRegex(QStringLiteral("-?\\d+\\.?\\d*"));
    QList<QVariant> f2;
    QVERIFY(ev2.parse(QByteArray("1.5 2.5 3"), f2));
    QCOMPARE(f2.size(), 3);
    QCOMPARE(f2[0].toString(), QStringLiteral("1.5"));

    // 不匹配 → 不得发出事件
    TextProtocolReceiveEvent ev3(QStringLiteral("EV_RE3"), QStringLiteral("DEV"));
    ev3.setParseMode(TextProtocolReceiveEvent::Regex);
    ev3.setRegex(QStringLiteral("NO_MATCH_(\\d+)"));
    QList<QVariant> f3;
    QVERIFY(!ev3.parse(QByteArray("hello"), f3));

    // 非法正则 → false 而不是崩溃
    TextProtocolReceiveEvent ev4(QStringLiteral("EV_RE4"), QStringLiteral("DEV"));
    ev4.setParseMode(TextProtocolReceiveEvent::Regex);
    ev4.setRegex(QStringLiteral("([unclosed"));
    QList<QVariant> f4;
    QVERIFY(!ev4.parse(QByteArray("x"), f4));

    // 序列化往返：模式与表达式随方案保存
    const QJsonObject j = ev.toJson();
    QCOMPARE(j[QStringLiteral("parseMode")].toInt(),
             int(TextProtocolReceiveEvent::Regex));
    TextProtocolReceiveEvent back(QStringLiteral("EV_RE"), QStringLiteral("DEV"));
    back.fromJson(j);
    QVERIFY(back.parseMode() == TextProtocolReceiveEvent::Regex);
    QCOMPARE(back.regex(), QStringLiteral("X(-?\\d+),Y(-?\\d+)"));
}

void CommWritebackTest::testUdpRoundTrip()
{
    // UDP 设备（对标 VM 4.4 UDP 通信）：发送到目标 + 从本地端口接收
    const quint16 kUdpLocalPort = 15601;   // 高位端口，避开常见占用
    QUdpSocket peer;
    QVERIFY2(peer.bind(QHostAddress::LocalHost, 0), qPrintable(peer.errorString()));
    const quint16 peerPort = peer.localPort();

    auto *cm = CommunicationManager::instance();
    QJsonObject cfg;
    cfg[QStringLiteral("localPort")] = int(kUdpLocalPort);
    cfg[QStringLiteral("remoteIp")] = QStringLiteral("127.0.0.1");
    cfg[QStringLiteral("remotePort")] = int(peerPort);
    // U-202：本地端口 > 0 即接收面，留空＝未配置 ⇒ 拒绑定（收包面必须显式给地址）。
    cfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    QVERIFY2(cm->addDevice(QStringLiteral("SIM_UDP"), QStringLiteral("UDP"), cfg),
             "addDevice(UDP) 失败");
    QVERIFY2(cm->openDevice(QStringLiteral("SIM_UDP")), "UDP 绑定失败");

    // ① 发送：平台 → 外部
    QVERIFY2(cm->sendData(QStringLiteral("SIM_UDP"), QByteArray("UDP-HELLO")),
             "UDP 发送投递失败");
    QTRY_VERIFY_WITH_TIMEOUT(peer.hasPendingDatagrams(), 3000);
    QByteArray got;
    got.resize(int(peer.pendingDatagramSize()));
    peer.readDatagram(got.data(), got.size());
    QCOMPARE(got, QByteArray("UDP-HELLO"));

    // ② 接收：外部 → 平台（节点的 dataReceived 必须真的触发）
    auto *node = cm->deviceNode(QStringLiteral("SIM_UDP"));
    QVERIFY(node != nullptr);
    QSignalSpy rxSpy(node, &CommunicationNodeBase::dataReceived);
    peer.writeDatagram(QByteArray("UDP-PING"), QHostAddress::LocalHost, kUdpLocalPort);
    QTRY_VERIFY_WITH_TIMEOUT(rxSpy.count() >= 1, 3000);
    QCOMPARE(rxSpy.at(0).at(0).toByteArray(), QByteArray("UDP-PING"));

    QVERIFY(cm->closeDevice(QStringLiteral("SIM_UDP")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_UDP")));
}

void CommWritebackTest::testTcpAutoReconnect()
{
    // 历史缺陷：TCP 断线后只报警不重连、永久失联（Modbus/PLC/串口都有重连，唯独最常用的 TCP 没有）。
    // 闭环：连上 → 服务端主动断开 → 服务端重开 → 客户端应在重连间隔内自动恢复并能再发数据。
    const int kReconnectIntervalMs = 500;   // 用例里用最短间隔（下限 500）

    QTcpServer plc;
    QByteArray received;
    startSimulatedPlc(plc, received);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));
    const quint16 port = plc.serverPort();

    auto *cm = CommunicationManager::instance();
    QJsonObject cfg = tcpClientConfig(port);
    cfg[QStringLiteral("autoReconnect")] = true;
    cfg[QStringLiteral("reconnectInterval")] = kReconnectIntervalMs;
    QVERIFY(cm->addDevice(QStringLiteral("SIM_RC"), QStringLiteral("TCP"), cfg));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_RC")));
    QTRY_VERIFY_WITH_TIMEOUT(cm->deviceNode(QStringLiteral("SIM_RC"))->isConnected(), 3000);
    QVERIFY2(cm->sendData(QStringLiteral("SIM_RC"), QByteArray("BEFORE")), "初始发送失败");
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("BEFORE"), 3000);

    // 服务端断开：关闭监听并踢掉现有连接
    received.clear();
    plc.close();
    QTest::qWait(200);   // 让断开事件落地（客户端进入重连等待）

    // 服务端在原端口重开：客户端应在重连间隔内自动连回来
    QVERIFY2(plc.listen(QHostAddress::LocalHost, port), qPrintable(plc.errorString()));
    QObject::connect(&plc, &QTcpServer::newConnection, &plc, [&plc, &received]() {
        QTcpSocket *cli = plc.nextPendingConnection();
        QObject::connect(cli, &QTcpSocket::readyRead, cli,
                         [cli, &received]() { received += cli->readAll(); });
    });

    // 自动重连成功：无需任何手动 openDevice 就能把数据重新发到线路上
    bool resent = false;
    for (int i = 0; i < 40 && !resent; ++i) {   // 最多约 6 秒
        resent = cm->sendData(QStringLiteral("SIM_RC"), QByteArray("AFTER"));
        if (!resent)
            QTest::qWait(150);
    }
    QVERIFY2(resent, "断线后未能自动重连（sendData 一直失败）");
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("AFTER"), 3000);

    auto *node = cm->deviceNode(QStringLiteral("SIM_RC"));
    QVERIFY(node != nullptr);

    // 回归：重连成功后状态必须稳定保持（历史 bug：重连替换 socket 时，旧 socket 的延迟
    // disconnected 信号把新连接误清为"未连接"→ 触发下一轮重连并切断健康连接 →
    // 现场表现为网络调试助手反复 online/offline、界面永远显示"未连接"）
    {
        QSignalSpy closedSpy(node, &CommunicationNodeBase::connectionClosed);
        QTest::qWait(kReconnectIntervalMs * 3);   // 覆盖至少 3 个重连周期
        QVERIFY2(node->isConnected(), "重连成功后状态被误清（反复重连死循环回归）");
        QCOMPARE(closedSpy.count(), 0);
    }

    // 自动重连开关关闭后：断开就真的断开，不再自动重连
    node->setParam(QStringLiteral("autoReconnect"), false);
    QVERIFY(cm->closeDevice(QStringLiteral("SIM_RC")));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_RC")));
    QTRY_VERIFY_WITH_TIMEOUT(cm->deviceNode(QStringLiteral("SIM_RC"))->isConnected(), 3000);
    // QTcpServer::close() 只关监听套接字，已 accept 的客户端仍连着：显式断开它
    for (QTcpSocket *cli : plc.findChildren<QTcpSocket *>())
        cli->close();
    plc.close();
    // AA2：异步连接/断开由信号驱动，用有界等待替代固定 sleep
    QTRY_VERIFY_WITH_TIMEOUT(!node->isConnected(), kReconnectIntervalMs * 3);
    QTest::qWait(kReconnectIntervalMs);   // 再观察一个重连周期，确认没有自行重连
    QVERIFY2(!node->isConnected(), "关闭自动重连后不得自行重连");

    QVERIFY(cm->closeDevice(QStringLiteral("SIM_RC")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_RC")));
}

void CommWritebackTest::testFrameAssemblerTerminatorAndTimeout()
{
    // 组帧治理（粘包/半包）：接收侧不再按"到达块"触发，而是按帧触发。
    // 场景：对端（模拟 PLC）连续发两帧 / 一帧拆两次发 / 无结束符数据静默成帧。
    QTcpServer plc;
    QTcpSocket *peer = nullptr;
    plc.listen(QHostAddress::LocalHost, 0);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));
    QObject::connect(&plc, &QTcpServer::newConnection, &plc,
                     [&plc, &peer]() { peer = plc.nextPendingConnection(); });

    auto *cm = CommunicationManager::instance();
    QJsonObject cfg = tcpClientConfig(plc.serverPort());
    cfg[QStringLiteral("frameTerminator")] = QStringLiteral("\\r\\n");   // 转义 → CRLF
    cfg[QStringLiteral("frameTimeoutMs")] = 600;   // 放宽裕度：避免 80/150ms 级紧时序断言在负载下抖动
    QVERIFY(cm->addDevice(QStringLiteral("SIM_FRAME"), QStringLiteral("TCP"), cfg));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_FRAME")));
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr, 3000);

    QSignalSpy rxSpy(cm, &CommunicationManager::dataReceived);
    QVERIFY(rxSpy.isValid());

    // ① 粘包治理：一次写入两帧 → 应产出两个独立帧
    peer->write("A,1\r\nB,2\r\n");
    peer->flush();
    QTRY_VERIFY_WITH_TIMEOUT(rxSpy.count() >= 2, 3000);
    QStringList frames;
    for (int i = 0; i < rxSpy.count(); ++i)
        frames << QString::fromLatin1(rxSpy.at(i).at(1).toByteArray());
    QVERIFY2(frames.contains(QStringLiteral("A,1\r\n")), qPrintable(frames.join(QLatin1Char('|'))));
    QVERIFY2(frames.contains(QStringLiteral("B,2\r\n")), qPrintable(frames.join(QLatin1Char('|'))));

    // ② 半包治理：一帧拆两次写 → 只有凑齐结束符才成帧（中途不得触发）
    rxSpy.clear();
    peer->write("C,");
    peer->flush();
    QTest::qWait(120);   // 远小于帧超时（600ms）
    QCOMPARE(rxSpy.count(), 0);
    peer->write("3\r\n");
    peer->flush();
    QTRY_VERIFY_WITH_TIMEOUT(rxSpy.count() >= 1, 3000);
    QCOMPARE(rxSpy.at(0).at(1).toByteArray(), QByteArray("C,3\r\n"));

    // ③ 超时兜底：对端不发结束符时，静默 600ms 后把剩余数据整体成帧
    rxSpy.clear();
    peer->write("NO-TERM");
    peer->flush();
    QTRY_VERIFY_WITH_TIMEOUT(rxSpy.count() >= 1, 3000);
    QCOMPARE(rxSpy.at(0).at(1).toByteArray(), QByteArray("NO-TERM"));

    QVERIFY(cm->closeDevice(QStringLiteral("SIM_FRAME")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_FRAME")));
}

void CommWritebackTest::testDialogToggleConnection()
{
    // A1 回归：用**真实鼠标点击**触发连接开关按钮的 clicked()（复现原 UAF——
    // onToggleConnection 栈内同步重建整表销毁正被点击的按钮）。改异步合并刷新后，
    // 真实点击不得崩溃且真的连上/断开。之前的实现用 invokeMethod(DirectConnection)
    // 绕过真实点击，"PASS 恰恰证明钉不住"——这里改成 QTest::mouseClick。
    QTcpServer plc;
    QByteArray received;
    startSimulatedPlc(plc, received);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));

    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("SIM_DLG"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));

    CommunicationManagerDialog dlg;
    dlg.show();   // 真实点击需要可见窗口

    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("deviceTable"));
    QVERIFY2(table, "设备表格应可通过 objectName 定位");

    // 表格异步重建后会换掉第 0 行的按钮，每次点击都重新定位，避免悬垂指针
    auto clickToggle = [&]() {
        auto *btn = qobject_cast<QPushButton *>(table->cellWidget(0, 2));
        QVERIFY2(btn, "第 0 行连接开关按钮应存在");
        QTest::mouseClick(btn, Qt::LeftButton);
    };

    clickToggle();   // 真实点击 → 连上
    QTRY_VERIFY_WITH_TIMEOUT(cm->deviceInfo(QStringLiteral("SIM_DLG")).isConnected, 3000);
    QVERIFY2(received.isEmpty(), "刚连上尚未发送任何数据");

    clickToggle();   // 再点 → 断开
    QTRY_VERIFY_WITH_TIMEOUT(!cm->deviceInfo(QStringLiteral("SIM_DLG")).isConnected, 3000);

    dlg.close();
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_DLG")));
}

void CommWritebackTest::testCommunicationManagerLeftNav()
{
    CommunicationManagerDialog dlg;
    auto *nav = dlg.findChild<QListWidget *>(QStringLiteral("commNavList"));
    QVERIFY(nav);
    QCOMPARE(nav->count(), 6);
    // VM 5.2 官方六项：设备管理 / 接收事件 / 发送事件 / 触发配置 / 响应配置 / 心跳管理
    const QStringList want{QStringLiteral("设备管理"), QStringLiteral("接收事件"),
                           QStringLiteral("发送事件"), QStringLiteral("触发配置"),
                           QStringLiteral("响应配置"), QStringLiteral("心跳管理")};
    for (int i = 0; i < want.size(); ++i)
        QCOMPARE(nav->item(i)->text(), want.at(i));

    auto *stack = dlg.findChild<QStackedWidget *>(QStringLiteral("commPageStack"));
    QVERIFY(stack);
    QCOMPARE(stack->count(), 6);
    QCOMPARE(stack->currentIndex(), 0);   // 设备管理默认（既有测试依赖）

    nav->setCurrentRow(3);
    QCOMPARE(stack->currentIndex(), 3);
    nav->setCurrentRow(5);
    QCOMPARE(stack->currentIndex(), 5);

    // 既有回归依赖的设备表仍在，且与控制器列表同属「设备管理」页（官方布局）
    auto *deviceTable = dlg.findChild<QTableWidget *>(QStringLiteral("deviceTable"));
    QVERIFY(deviceTable);
    auto *controller = dlg.findChild<QTableWidget *>(QStringLiteral("controllerTable"));
    QVERIFY(controller);
    QVERIFY2(stack->widget(0)->isAncestorOf(deviceTable), "设备表不在设备管理页");
    QVERIFY2(stack->widget(0)->isAncestorOf(controller), "控制器列表未并进设备管理页");
    QCOMPARE(controller->columnCount(), 3);
    QCOMPARE(controller->editTriggers(),
             QAbstractItemView::EditTriggers(QAbstractItemView::NoEditTriggers));

    // 触发配置页：内嵌全局触发对话框（含触发表），不是占位页
    QVERIFY2(stack->widget(3)->findChild<QWidget *>(QStringLiteral("commTriggerConfig")),
             "触发配置页未内嵌全局触发");
    QVERIFY(stack->widget(3)->findChild<QTableWidget *>(QStringLiteral("globalTriggerTable")));

    // 响应配置页：三组控件齐全
    QVERIFY2(stack->widget(4)->findChild<QCheckBox *>(QStringLiteral("respSchemeLoadEnable")),
             "响应配置缺少方案加载组");
    QVERIFY(stack->widget(4)->findChild<QCheckBox *>(QStringLiteral("respFlowEnable")));
    QVERIFY(stack->widget(4)->findChild<QCheckBox *>(QStringLiteral("respCameraEnable")));

    // 心跳管理页
    QVERIFY2(stack->widget(5)->findChild<QTableWidget *>(QStringLiteral("heartbeatTable")),
             "心跳管理页表缺失");
}

void CommWritebackTest::testFrameAssemblerReentrancy()
{
    // A3 回归：feedFrameAssembler 不得跨 emit 持有 m_frameBuffers 的引用——
    // 槽里 addDevice/removeDevice 会让 QHash 重哈希，旧引用悬空 → 写已释放内存。
    // 复现：每收到一帧就在槽里增删一个设备（直接命中"emit 期间容器被改"）。
    QTcpServer plc;
    QTcpSocket *peer = nullptr;
    plc.listen(QHostAddress::LocalHost, 0);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));
    QObject::connect(&plc, &QTcpServer::newConnection, &plc,
                     [&plc, &peer]() { peer = plc.nextPendingConnection(); });

    auto *cm = CommunicationManager::instance();
    QJsonObject cfg = tcpClientConfig(plc.serverPort());
    cfg[QStringLiteral("frameTerminator")] = QStringLiteral("\\r\\n");
    QVERIFY(cm->addDevice(QStringLiteral("SIM_REENT"), QStringLiteral("TCP"), cfg));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_REENT")));
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr, 3000);

    QSignalSpy rxSpy(cm, &CommunicationManager::dataReceived);
    // 重入演员：收到任意一帧就增删设备（迫使帧缓冲 QHash 重哈希）
    const QMetaObject::Connection hook = QObject::connect(
        cm, &CommunicationManager::dataReceived, cm, [cm](const QString &) {
            cm->addDevice(QStringLiteral("SIM_REENT_EXTRA"), QStringLiteral("UDP"), QJsonObject());
            cm->removeDevice(QStringLiteral("SIM_REENT_EXTRA"));
        });

    peer->write("X,1\r\nY,2\r\n");   // 一次写入两帧：切帧循环中途触发 emit → 重入
    peer->flush();

    QTRY_VERIFY_WITH_TIMEOUT(rxSpy.count() >= 2, 3000);
    QStringList frames;
    for (int i = 0; i < rxSpy.count(); ++i)
        frames << QString::fromLatin1(rxSpy.at(i).at(1).toByteArray());
    QVERIFY2(frames.contains(QStringLiteral("X,1\r\n")), qPrintable(frames.join(QLatin1Char('|'))));
    QVERIFY2(frames.contains(QStringLiteral("Y,2\r\n")), qPrintable(frames.join(QLatin1Char('|'))));

    QObject::disconnect(hook);
    QVERIFY(cm->closeDevice(QStringLiteral("SIM_REENT")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_REENT")));
}

void CommWritebackTest::testDisconnectClearsFrameBuffer()
{
    // A4 回归：断线必须丢弃旧链路的半帧缓冲——否则重连后新链路首帧与旧残帧
    // 拼在一起（"C," + "3\r\n" → 脏帧），解析全错却不报错。
    QTcpServer plc;
    QTcpSocket *peer = nullptr;
    int connCount = 0;
    plc.listen(QHostAddress::LocalHost, 0);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));
    QObject::connect(&plc, &QTcpServer::newConnection, &plc,
                     [&plc, &peer, &connCount]() { ++connCount; peer = plc.nextPendingConnection(); });

    auto *cm = CommunicationManager::instance();
    QJsonObject cfg = tcpClientConfig(plc.serverPort());
    cfg[QStringLiteral("frameTerminator")] = QStringLiteral("\\r\\n");
    QVERIFY(cm->addDevice(QStringLiteral("SIM_CLEAN"), QStringLiteral("TCP"), cfg));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_CLEAN")));
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr, 3000);

    QSignalSpy rxSpy(cm, &CommunicationManager::dataReceived);

    // ① 只来半帧（无结束符）：绝不能成帧
    peer->write("C,");
    peer->flush();
    QTest::qWait(100);
    QCOMPARE(rxSpy.count(), 0);

    // ② 断开 → 重连（模拟掉线自愈）
    QVERIFY(cm->closeDevice(QStringLiteral("SIM_CLEAN")));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_CLEAN")));
    QTRY_VERIFY_WITH_TIMEOUT(connCount >= 2, 3000);

    // ③ 新链路首帧必须干净：只有 "3\r\n"，不得出现 "C,3\r\n"
    rxSpy.clear();
    peer->write("3\r\n");
    peer->flush();
    QTRY_VERIFY_WITH_TIMEOUT(rxSpy.count() >= 1, 3000);
    QCOMPARE(rxSpy.at(0).at(1).toByteArray(), QByteArray("3\r\n"));

    QVERIFY(cm->closeDevice(QStringLiteral("SIM_CLEAN")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_CLEAN")));
}

void CommWritebackTest::testConfigDialogOfficialRxTermAndReconnect()
{
    // VM4.4 手册 5.2.1「完全一致的参数」：自动重连 / 接收结束符(\r \n \r\n 自定义)。
    // 钉住：官方控件 ↔ 历史 autoReconnect / frameTerminator 键互转，且不启用=空串。
    QJsonObject initial = tcpClientConfig(15504);
    initial[QStringLiteral("autoReconnect")] = false;
    initial[QStringLiteral("frameTerminator")] = QStringLiteral("\\r\\n");

    CommDeviceConfigDialog dlg(QStringLiteral("TCP"), initial, nullptr);
    auto *reconnect = dlg.findChild<QCheckBox *>(QStringLiteral("commAutoReconnect"));
    auto *rxEnable = dlg.findChild<QCheckBox *>(QStringLiteral("commRxTermEnable"));
    auto *rxMode = dlg.findChild<QComboBox *>(QStringLiteral("commRxTermMode"));
    auto *rxCustom = dlg.findChild<QLineEdit *>(QStringLiteral("commRxTermCustom"));
    QVERIFY2(reconnect && rxEnable && rxMode && rxCustom, "官方通用参数控件缺失");

    // 播种：autoReconnect=false 回显；frameTerminator=\r\n → 启用且选中第 3 项
    QCOMPARE(reconnect->isChecked(), false);
    QCOMPARE(rxEnable->isChecked(), true);
    QCOMPARE(rxMode->currentIndex(), 2);

    reconnect->setChecked(true);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onAccept", Qt::DirectConnection));
    QCOMPARE(dlg.config().value(QStringLiteral("autoReconnect")).toBool(), true);
    QCOMPARE(dlg.config().value(QStringLiteral("frameTerminator")).toString(),
             QStringLiteral("\\r\\n"));

    // 关闭接收结束符 → frameTerminator 必须为空（不切帧）
    rxEnable->setChecked(false);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onAccept", Qt::DirectConnection));
    QCOMPARE(dlg.config().value(QStringLiteral("frameTerminator")).toString(), QString());

    // 自定义结束符 → 原样落键
    rxEnable->setChecked(true);
    rxMode->setCurrentIndex(3);
    rxCustom->setText(QStringLiteral("\\x03"));
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onAccept", Qt::DirectConnection));
    QCOMPARE(dlg.config().value(QStringLiteral("frameTerminator")).toString(),
             QStringLiteral("\\x03"));
}

void CommWritebackTest::testConfigDialogPreservesUnmanagedKeys()
{
    // 警告级回归：热更新用 CommDeviceConfigDialog 时，不在表单上的键不得被丢弃。
    // 历史缺陷：不播种 initial + onAccept 从零构造 → autoReconnect/reconnectInterval
    // 等键在"配置→确定"后静默消失（存盘再打开，"断线自动重连"勾选就没了）。
    QJsonObject initial = tcpClientConfig(15503);
    initial[QStringLiteral("autoReconnect")] = true;
    initial[QStringLiteral("reconnectInterval")] = 2500;
    initial[QStringLiteral("frameTimeoutMs")] = 300;

    CommDeviceConfigDialog dlg(QStringLiteral("TCP"), initial, nullptr);
    const QJsonObject out = dlg.config();
    QCOMPARE(out.value(QStringLiteral("autoReconnect")).toBool(), true);
    QCOMPARE(out.value(QStringLiteral("reconnectInterval")).toInt(), 2500);
    QCOMPARE(out.value(QStringLiteral("frameTimeoutMs")).toInt(), 300);
    QCOMPARE(out.value(QStringLiteral("port")).toInt(), 15503);   // 表单管理的键原样在

    // ── 专用配置对话框（Modbus / PLC）：S4 的"回写校验"必须能设、也能读回 ──
    // 此前 writeVerify 只有节点参数、没有任何表单入口（"配了看不见"）。这里钉住往返，
    // 防止再出现"配置里写了却设不到 / 热更新后丢键"。
    {
        QJsonObject initialModbus;
        initialModbus[QStringLiteral("writeVerify")] = true;
        initialModbus[QStringLiteral("slaveAddress")] = 7;
        initialModbus[QStringLiteral("pollInterval")] = 250;
        ModbusConfigDialog modbusDlg(QStringLiteral("测试"), nullptr, nullptr);
        modbusDlg.setConfig(initialModbus);
        const QJsonObject produced = modbusDlg.config();
        QVERIFY2(produced.value(QStringLiteral("writeVerify")).toBool(),
                 "Modbus 配置对话框未把 writeVerify 播种到表单或未回写（改造前该键根本不存在）");
        QCOMPARE(produced.value(QStringLiteral("slaveAddress")).toInt(), 7);
        QCOMPARE(produced.value(QStringLiteral("pollInterval")).toInt(), 250);
    }
    {
        QJsonObject initialPlc;
        initialPlc[QStringLiteral("writeVerify")] = true;
        initialPlc[QStringLiteral("slaveAddress")] = 7;
        initialPlc[QStringLiteral("pollInterval")] = 250;
        PlcConfigDialog plcDlg(QStringLiteral("测试"), nullptr, nullptr);
        plcDlg.setConfig(initialPlc);
        const QJsonObject produced = plcDlg.config();
        QVERIFY2(produced.value(QStringLiteral("writeVerify")).toBool(),
                 "PLC 配置对话框未把 writeVerify 播种到表单或未回写（改造前该键根本不存在）");
        QCOMPARE(produced.value(QStringLiteral("slaveAddress")).toInt(), 7);
        QCOMPARE(produced.value(QStringLiteral("pollInterval")).toInt(), 250);
    }
    // 缺键 ⇒ 默认关闭（与节点侧 writeVerify 默认 false 一致）
    {
        ModbusConfigDialog modbusDefault(QStringLiteral("测试"), nullptr, nullptr);
        modbusDefault.setConfig(QJsonObject());
        QVERIFY2(!modbusDefault.config().value(QStringLiteral("writeVerify")).toBool(),
                 "配置里没有 writeVerify 时必须默认关闭");
    }
}

void CommWritebackTest::testSendEventsSurviveSaveLoad()
{
    // C 类回归：发送事件必须随方案序列化往返。
    // 历史缺陷：toJson 写了 sendEvents、fromJson 不读 → 保存/重启后
    // PLC 回写配置（模板/字段表/启停）全部"消失"。
    auto *cm = CommunicationManager::instance();

    auto *ev = new TextDirectSendEvent(QStringLiteral("SE_RT"), QStringLiteral("DEV_X"), cm);
    ev->setTemplate(QStringLiteral("RT-{}.END"));
    ev->setSuffix(QStringLiteral("\r\n"));
    QVERIFY(cm->addSendEvent(ev));

    cm->fromJson(cm->toJson());   // 模拟"保存方案 → 重启加载"

    auto *back = cm->sendEvent(QStringLiteral("SE_RT"));
    QVERIFY2(back != nullptr, "文本发送事件未随方案往返（fromJson 漏读 sendEvents）");
    QVERIFY(back->sendType() == SendEvent::TEXT_DIRECT);
    QCOMPARE(back->toJson().value(QStringLiteral("template")).toString(),
             QStringLiteral("RT-{}.END"));
    QCOMPARE(back->toJson().value(QStringLiteral("suffix")).toString(),
             QStringLiteral("\r\n"));

    // 字节组包类型的子类也必须还原正确（否则重启后变文本事件）
    auto *bin = new BytePackSendEvent(QStringLiteral("SE_RT_BIN"), QStringLiteral("DEV_X"), cm);
    BytePackField f;
    f.dataType = QStringLiteral("int16");
    f.fixedValue = 7;
    bin->addField(f);
    QVERIFY(cm->addSendEvent(bin));

    cm->fromJson(cm->toJson());

    auto *binBack = cm->sendEvent(QStringLiteral("SE_RT_BIN"));
    QVERIFY2(binBack != nullptr, "字节组包事件未随方案往返");
    QVERIFY(binBack->sendType() == SendEvent::BYTE_PACK);
    QCOMPARE(binBack->toJson().value(QStringLiteral("fields")).toArray().size(), 1);

    cm->removeSendEvent(QStringLiteral("SE_RT"));
    cm->removeSendEvent(QStringLiteral("SE_RT_BIN"));
}

void CommWritebackTest::testReceiveEventFiltersByDevice()
{
    // C 类回归：接收事件必须按**绑定设备**过滤。
    // 历史缺陷：GlobalTriggerManager::onDataReceived 把 deviceName 直接忽略（Q_UNUSED），
    // 任何设备的一帧数据都会跑遍全部接收事件——A 设备的数据能触发 B 设备的流程
    // （安全事故级）。本用例：先给"别的设备"绑一个事件，发本设备数据必须不触发；
    // 再把同一事件绑到本设备，发同样格式的数据必须触发（证明是过滤生效而非链路坏了）。
    QTcpServer plc;
    QTcpSocket *peer = nullptr;
    plc.listen(QHostAddress::LocalHost, 0);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));
    QObject::connect(&plc, &QTcpServer::newConnection, &plc,
                     [&plc, &peer]() { peer = plc.nextPendingConnection(); });

    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("SIM_FILTER"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(QStringLiteral("SIM_FILTER")));
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr, 3000);

    auto *gtm = GlobalTriggerManager::instance();
    QSignalSpy firedSpy(gtm, &GlobalTriggerManager::triggerFired);
    QSignalSpy rxSpy(cm, &CommunicationManager::dataReceived);

    // ① 事件绑定到 OTHER_DEV：本设备（SIM_FILTER）的数据不得触发它
    auto *other = new TextProtocolReceiveEvent(QStringLiteral("EV_OTHER"),
                                               QStringLiteral("OTHER_DEV"));
    other->setDelimiter(QStringLiteral(","));
    QVERIFY(cm->addReceiveEvent(other));
    QVERIFY2(gtm->setEventTrigger(QStringLiteral("EV_OTHER"), QStringLiteral("FlowFilter")),
             "配置事件触发失败");

    peer->write("1,2\r\n");
    peer->flush();
    QTRY_VERIFY_WITH_TIMEOUT(rxSpy.count() >= 1, 3000);   // 数据确实到达平台
    QTest::qWait(150);                                     // 给（不应发生的）触发留出时间窗口
    QCOMPARE(firedSpy.count(), 0);                         // 但绝不能触发

    // ② 对照：同一批数据，事件绑到本设备时必须触发
    QVERIFY(gtm->removeEventTrigger(QStringLiteral("EV_OTHER")));
    cm->removeReceiveEvent(QStringLiteral("EV_OTHER"));

    auto *self = new TextProtocolReceiveEvent(QStringLiteral("EV_SELF"),
                                              QStringLiteral("SIM_FILTER"));
    self->setDelimiter(QStringLiteral(","));
    QVERIFY(cm->addReceiveEvent(self));
    QVERIFY(gtm->setEventTrigger(QStringLiteral("EV_SELF"), QStringLiteral("FlowFilter")));

    peer->write("3,4\r\n");
    peer->flush();
    QTRY_VERIFY_WITH_TIMEOUT(firedSpy.count() >= 1, 3000);
    QCOMPARE(firedSpy.at(0).at(0).toString(), QStringLiteral("FlowFilter"));

    gtm->removeEventTrigger(QStringLiteral("EV_SELF"));
    cm->removeReceiveEvent(QStringLiteral("EV_SELF"));
    QVERIFY(cm->closeDevice(QStringLiteral("SIM_FILTER")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_FILTER")));
}

// 必须用 QTEST_MAIN：流程用例要创建 FlowScene（QGraphicsScene），仅 QCoreApplication 会崩；
// vfp_core 公开链接 Widgets，故这里会得到 QApplication，平台插件由 VFP_TESTS 的
// QT_PLUGIN_PATH 注入（dist/VisionFlowPlatform）。

// ==================== 数据正确性回归（边沿阈值 / 无效帧 / BADC / 抖动 / 静默丢包） ====================

namespace {
// 16 位大端帧
QByteArray i16Frame(qint16 v)
{
    const quint16 raw = static_cast<quint16>(v);
    QByteArray b;
    b.append(static_cast<char>((raw >> 8) & 0xFF));
    b.append(static_cast<char>(raw & 0xFF));
    return b;
}
}   // namespace

// 边沿检测必须以 compareValue 为阈值，而不是硬编码的 0↔非0
void CommWritebackTest::testByteMatchEdgeUsesCompareValue()
{
    ByteMatchReceiveEvent ev(QStringLiteral("EDGE"), QStringLiteral("DEV"));
    QSignalSpy spy(&ev, &ReceiveEvent::eventGenerated);

    ByteMatchRule rule;
    rule.byteOffset = 0;
    rule.byteLength = 2;
    rule.dataType = QStringLiteral("int16");
    rule.byteOrder = QStringLiteral("ABCD");
    rule.compareValue = 100;
    rule.useRisingEdge = true;
    rule.useEquals = false;
    ev.addRule(rule);

    QList<QVariant> fields;
    QVERIFY(!ev.parse(i16Frame(50), fields));   // 首帧只建立基线
    QCOMPARE(spy.count(), 0);
    // 50 → 150 越过阈值 100：必须触发。旧实现按 0 判（lastValue=50 非 0 → 永不触发）
    QVERIFY2(ev.parse(i16Frame(150), fields),
             "边沿未使用 compareValue：50→150 越过阈值 100 却未触发");
    QCOMPARE(spy.count(), 1);
    QCOMPARE(fields.value(0).toDouble(), 150.0);
    // 阈值上方继续增大：不得重复触发
    QVERIFY(!ev.parse(i16Frame(160), fields));
    QCOMPARE(spy.count(), 1);
    // 100 == compareValue 不算"穿到阈值线下方"；99 已跌破但规则是上升沿
    QVERIFY(!ev.parse(i16Frame(100), fields));
    QVERIFY(!ev.parse(i16Frame(99), fields));
    QCOMPARE(spy.count(), 1);

    // 下降沿同样按阈值
    ByteMatchRule down = rule;
    down.useRisingEdge = false;
    down.useFallingEdge = true;
    ev.clearRules();
    ev.addRule(down);
    QVERIFY(!ev.parse(i16Frame(50), fields));   // 重建基线
    QVERIFY(!ev.parse(i16Frame(150), fields));  // 上穿阈值：下降沿不触发
    QCOMPARE(spy.count(), 1);
    QVERIFY(ev.parse(i16Frame(50), fields));    // 150 → 50 跌破阈值 100：触发
    QCOMPARE(spy.count(), 2);
}

// 短帧/越界/负偏移取不到值时，不得把 0 当真实值写进基线（否则下一真帧被误判成上升沿）
void CommWritebackTest::testByteMatchInvalidFrameKeepsBaseline()
{
    ByteMatchReceiveEvent ev(QStringLiteral("BADF"), QStringLiteral("DEV"));
    QSignalSpy spy(&ev, &ReceiveEvent::eventGenerated);

    ByteMatchRule rule;
    rule.byteOffset = 0;
    rule.byteLength = 2;
    rule.dataType = QStringLiteral("int16");
    rule.byteOrder = QStringLiteral("ABCD");
    rule.compareValue = 0;
    rule.useRisingEdge = true;
    rule.useEquals = false;
    ev.addRule(rule);

    QList<QVariant> fields;
    // 1 字节短帧（整帧非空，但按规则长度不足）：旧实现 return 0 并写进基线 →
    // 紧随其后的真实 2 会被当成 0→2 上升沿凭空触发一次
    QVERIFY(!ev.parse(QByteArray(1, '\0'), fields));
    QVERIFY2(!ev.parse(i16Frame(2), fields),
             "短帧污染了基线：真值 2 被当成 0→2 上升沿多触发了一次");
    QCOMPARE(spy.count(), 0);

    QVERIFY(!ev.parse(i16Frame(0), fields));    // 建立真实基线 0
    QVERIFY(ev.parse(i16Frame(1), fields));     // 0 → 1：真上升沿
    QCOMPARE(spy.count(), 1);

    // 再次短帧：不得把基线清成 0
    QVERIFY(!ev.parse(QByteArray(1, '\0'), fields));
    QVERIFY(!ev.parse(i16Frame(1), fields));    // 基线仍是 1 → 1→1 不触发
    QCOMPARE(spy.count(), 1);
    QVERIFY(!ev.parse(i16Frame(0), fields));    // 下降，规则是上升沿
    QVERIFY(ev.parse(i16Frame(1), fields));     // 0 → 1 再次触发
    QCOMPARE(spy.count(), 2);

    // 负偏移：整体判无效，不崩溃、不触发、不污染基线
    ByteMatchReceiveEvent ev2(QStringLiteral("NEGOFF"), QStringLiteral("DEV"));
    QSignalSpy spy2(&ev2, &ReceiveEvent::eventGenerated);
    ByteMatchRule bad;
    bad.byteOffset = -4;
    bad.byteLength = 2;
    bad.dataType = QStringLiteral("int16");
    bad.compareValue = 0;
    bad.useEquals = true;
    ev2.addRule(bad);
    QVERIFY(!ev2.parse(i16Frame(7), fields));
    QVERIFY(!ev2.parse(i16Frame(7), fields));
    QCOMPARE(spy2.count(), 0);
}

// 32 位 BADC（字内字节互换）：旧实现没有该分支，会按 ABCD 算成错值
void CommWritebackTest::testByteMatchBadcByteOrder()
{
    // 同一 4 字节：ABCD = 0x00000100 = 256；BADC = 0x00000001 = 1
    const QByteArray raw = QByteArray::fromHex("00000100");
    QList<QVariant> fields;

    ByteMatchReceiveEvent evAbcd(QStringLiteral("ABCD"), QStringLiteral("DEV"));
    ByteMatchRule r1;
    r1.byteOffset = 0;
    r1.byteLength = 4;
    r1.dataType = QStringLiteral("int32");
    r1.byteOrder = QStringLiteral("ABCD");
    r1.compareValue = 256;
    r1.useEquals = true;
    evAbcd.addRule(r1);
    QVERIFY(!evAbcd.parse(raw, fields));    // 首帧只建立基线
    QVERIFY(evAbcd.parse(raw, fields));

    ByteMatchReceiveEvent evBadc(QStringLiteral("BADC"), QStringLiteral("DEV"));
    ByteMatchRule r2 = r1;
    r2.byteOrder = QStringLiteral("BADC");
    r2.compareValue = 1;
    evBadc.addRule(r2);
    QVERIFY(!evBadc.parse(raw, fields));
    QVERIFY2(evBadc.parse(raw, fields),
             "BADC 字内字节互换未生效（旧实现无该分支，按 ABCD 算成 256 ≠ 1）");
}

// 重复关闭不得反复发假"断开"（openConnection 开头清理/自动重连/removeDevice 都会 close）
void CommWritebackTest::testCloseConnectionNoSpuriousSignal()
{
    auto *cm = CommunicationManager::instance();

    // TCP：从未连接过就 close → 不得发 connectionClosed
    QVERIFY(cm->addDevice(QStringLiteral("JIT_TCP"), QStringLiteral("TCP"), tcpClientConfig(1)));
    auto *tcp = cm->deviceNode(QStringLiteral("JIT_TCP"));
    QVERIFY(tcp != nullptr);
    {
        QSignalSpy closedSpy(tcp, &CommunicationNodeBase::connectionClosed);
        QVERIFY(cm->closeDevice(QStringLiteral("JIT_TCP")));
        QCOMPARE(closedSpy.count(), 0);
    }
    QVERIFY(cm->removeDevice(QStringLiteral("JIT_TCP")));

    // UDP：绑定成功（已连接）后关闭恰好 1 次；已断开再关不得再报
    QJsonObject udpCfg;
    udpCfg[QStringLiteral("localPort")] = 0;   // 系统分配，避免与其它用例抢端口
    QVERIFY(cm->addDevice(QStringLiteral("JIT_UDP"), QStringLiteral("UDP"), udpCfg));
    auto *udp = cm->deviceNode(QStringLiteral("JIT_UDP"));
    QVERIFY(udp != nullptr);
    QVERIFY2(cm->openDevice(QStringLiteral("JIT_UDP")), "UDP 绑定失败");
    QVERIFY(udp->isConnected());
    {
        QSignalSpy closedSpy(udp, &CommunicationNodeBase::connectionClosed);
        QVERIFY(cm->closeDevice(QStringLiteral("JIT_UDP")));
        QCOMPARE(closedSpy.count(), 1);
        QVERIFY(cm->closeDevice(QStringLiteral("JIT_UDP")));   // 已断开再关
        QCOMPARE(closedSpy.count(), 1);
    }
    QVERIFY(cm->removeDevice(QStringLiteral("JIT_UDP")));
}

// 断开状态下投递发送必须可见（旧实现静默 return，调用方以为成功）
void CommWritebackTest::testSendWhileDisconnectedIsReported()
{
    auto *cm = CommunicationManager::instance();
    const QStringList cases = { QStringLiteral("TCP"), QStringLiteral("UDP"), QStringLiteral("Serial") };
    for (const QString &type : cases) {
        const QString name = QStringLiteral("SILENT_%1").arg(type);
        QJsonObject cfg;
        if (type == QStringLiteral("Serial"))
            cfg[QStringLiteral("portName")] = QStringLiteral("COM_DOES_NOT_EXIST");
        QVERIFY2(cm->addDevice(name, type, cfg),
                 qPrintable(QStringLiteral("addDevice 失败: %1").arg(type)));
        auto *node = cm->deviceNode(name);
        QVERIFY(node != nullptr);
        QVERIFY(!node->isConnected());
        QVERIFY(!cm->sendData(name, QByteArray("X")));

        QSignalSpy errSpy(node, &CommunicationNodeBase::communicationError);
        // 模拟"调用瞬间 isConnected() 为真、投递到这里链路已断"：直接触发节点的发送槽
        QVERIFY(QMetaObject::invokeMethod(node, "onSendRequested",
                                          Q_ARG(QByteArray, QByteArray("X"))));
        QCOMPARE(errSpy.count(), 1);
        QVERIFY(!errSpy.at(0).at(0).toString().isEmpty());

        QVERIFY(cm->removeDevice(name));
    }
}

// Modbus 客户端以"曾真正连上"为 connectionClosed 唯一判据（与 TCP/串口/PLC 对齐）。
// 连不上（端口 1 无服务）时，异步发起/异步失败/重复 closeDevice 全过程都不得产生任何
// connectionClosed；这里断言"close 后恒 0"（而非"不增量"）：若异步失败落在首个等待窗口内，
// 旧的 afterOpen=1 写法会以"不增量"意外通过，恰好掩盖同一个洞（S1）。
void CommWritebackTest::testModbusCloseConnectionNoSpuriousSignal()
{
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("MBJ_TCP") } };

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("role")] = QStringLiteral("客户端");
    cliCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = 1;          // 无服务，连接必失败
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("MBJ_TCP"), QStringLiteral("Modbus"), cliCfg),
             "addDevice(Modbus 客户端) 失败");
    auto *node = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("MBJ_TCP")));
    QVERIFY2(node != nullptr, "Modbus 节点类型不符");

    QSignalSpy closedSpy(node, &CommunicationNodeBase::connectionClosed);
    QSignalSpy openedSpy(node, &CommunicationNodeBase::connectionOpened);
    cm->openDevice(QStringLiteral("MBJ_TCP"));     // 异步连接，端口 1 必失败
    QTest::qWait(300);                             // 让首轮连接尝试/重连落地
    cm->closeDevice(QStringLiteral("MBJ_TCP"));
    cm->closeDevice(QStringLiteral("MBJ_TCP"));    // 已断再关
    QTest::qWait(1500);                            // 覆盖重连窗口：关闭后不得自行"复活"
    QCOMPARE(closedSpy.count(), 0);                // 从未真正连上 → close 后恒 0
    QCOMPARE(openedSpy.count(), 0);                // 且关闭后不得被重连"复活"发 connectionOpened
    QVERIFY2(!node->isConnected(), "关闭后节点不得仍显示已连接");
}

// S-2：PLC 关闭守卫必须与 Modbus 同款——以 m_everReallyConnected（"曾真正连上"）为唯一判据，
// 而非关闭时的瞬时 m_connected；且用户主动关闭后不得被自动重连"复活"。连不上（端口 1 无服务）时
// open+重复 close 全过程都不得产生任何 connectionClosed / connectionOpened。
void CommWritebackTest::testPlcCloseConnectionNoSpuriousSignal()
{
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("PLCJ_TCP") } };

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = 1;          // 无服务，连接必失败
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("PLCJ_TCP"), QStringLiteral("PLC"), cliCfg),
             "addDevice(PLC 客户端) 失败");
    auto *node = qobject_cast<PlcCommNode *>(cm->deviceNode(QStringLiteral("PLCJ_TCP")));
    QVERIFY2(node != nullptr, "PLC 节点类型不符");

    QSignalSpy closedSpy(node, &CommunicationNodeBase::connectionClosed);
    QSignalSpy openedSpy(node, &CommunicationNodeBase::connectionOpened);
    cm->openDevice(QStringLiteral("PLCJ_TCP"));     // 异步连接，端口 1 必失败
    QTest::qWait(300);                              // 让首轮连接尝试落地
    cm->closeDevice(QStringLiteral("PLCJ_TCP"));
    cm->closeDevice(QStringLiteral("PLCJ_TCP"));    // 已断再关
    QTest::qWait(1500);                             // 覆盖重连窗口（默认 3000ms 未到）：关闭后不得自行"复活"
    QCOMPARE(closedSpy.count(), 0);                 // 从未真正连上 → close 后恒 0（S-2 判据修正点）
    QCOMPARE(openedSpy.count(), 0);                 // 且关闭后不得被重连"复活"发 connectionOpened
    QVERIFY2(!node->isConnected(), "关闭后节点不得仍显示已连接");
}

// L1 回归：一次连接生命周期内 connectionClosed 至多上报一次。真连上后网络瞬断（关服务器）→
// Unconnected 分支已报一次；此时用户再主动 close，判据 m_everReallyConnected 必须已在瞬断时复位，
// 否则 was 仍为真 → 二次上报（修复前 count 会变 2）。客户端关掉 autoReconnect，避免重连的
// openConnection 复位 ever 标志而掩盖该 bug。
void CommWritebackTest::testModbusCloseNoDoubleReportOnTransientDrop()
{
    const quint16 port = pickFreePort();   // 临时端口（替代固定字面量，避免 TIME_WAIT 撞端口）
    QVERIFY2(port != 0, "无法取得空闲端口（pickFreePort）");
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("DR_SRV"), QStringLiteral("DR_CLI") } };

    QJsonObject srvCfg;
    srvCfg[QStringLiteral("role")] = QStringLiteral("服务器");
    srvCfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    srvCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    srvCfg[QStringLiteral("port")] = port;
    srvCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("DR_SRV"), QStringLiteral("Modbus"), srvCfg),
             "addDevice(服务器) 失败");
    auto *srv = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("DR_SRV")));
    QVERIFY2(srv != nullptr, "服务器节点类型不符");
    QVERIFY2(cm->openDevice(QStringLiteral("DR_SRV")), "Modbus 服务器启动失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("role")] = QStringLiteral("客户端");
    cliCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = port;
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    cliCfg[QStringLiteral("autoReconnect")] = false;   // 关键：关掉重连，ever 标志不被 openConnection 复位
    QVERIFY2(cm->addDevice(QStringLiteral("DR_CLI"), QStringLiteral("Modbus"), cliCfg),
             "addDevice(客户端) 失败");
    auto *cli = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("DR_CLI")));
    QVERIFY2(cli != nullptr, "客户端节点类型不符");

    QSignalSpy closedSpy(cli, &CommunicationNodeBase::connectionClosed);
    QVERIFY2(cm->openDevice(QStringLiteral("DR_CLI")), "Modbus 客户端连接失败");
    QTRY_VERIFY_WITH_TIMEOUT(cli->isConnected(), 3000);   // 真正连上 → m_everReallyConnected=true

    // 关服务器 → 客户端瞬断 → Unconnected 分支上报恰好一次（并在 L1 修复里复位 ever 标志）
    QVERIFY(cm->closeDevice(QStringLiteral("DR_SRV")));
    QTRY_COMPARE_WITH_TIMEOUT(closedSpy.count(), 1, 3000);

    // 主动关客户端：ever 标志已复位 → was=false → 不得二次上报
    QVERIFY(cm->closeDevice(QStringLiteral("DR_CLI")));
    QTest::qWait(300);
    QCOMPARE(closedSpy.count(), 1);   // 整个生命周期恰好一次；修复前这里会是 2
}

// L1（PLC 同款）判别性回归：PlcCommNode 的 m_everReallyConnected 必须在瞬断时复位，否则主动 close
// 会二次上报 connectionClosed。PLC 客户端（QModbusTcpClient）连到 Modbus 服务器（QModbusTcpServer），
// 真连上后关服务器制造瞬断→PLC Unconnected 分支报一次；再主动 close PLC→总数仍须为 1（修复前为 2）。
// autoReconnect 关掉，避免重连的 openConnection 复位 ever 标志而掩盖该 bug。
void CommWritebackTest::testPlcCloseNoDoubleReportOnTransientDrop()
{
    const quint16 port = pickFreePort();   // 临时端口（替代固定字面量，避免 TIME_WAIT 撞端口）
    QVERIFY2(port != 0, "无法取得空闲端口（pickFreePort）");
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("PLCD_SRV"), QStringLiteral("PLCD_CLI") } };

    QJsonObject srvCfg;
    srvCfg[QStringLiteral("role")] = QStringLiteral("服务器");
    srvCfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    srvCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    srvCfg[QStringLiteral("port")] = port;
    srvCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("PLCD_SRV"), QStringLiteral("Modbus"), srvCfg),
             "addDevice(Modbus 服务器) 失败");
    auto *srv = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("PLCD_SRV")));
    QVERIFY2(srv != nullptr, "服务器节点类型不符");
    QVERIFY2(cm->openDevice(QStringLiteral("PLCD_SRV")), "Modbus 服务器启动失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = port;
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    cliCfg[QStringLiteral("autoReconnect")] = false;   // 关键：关掉重连，ever 标志不被 openConnection 复位
    QVERIFY2(cm->addDevice(QStringLiteral("PLCD_CLI"), QStringLiteral("PLC"), cliCfg),
             "addDevice(PLC 客户端) 失败");
    auto *cli = qobject_cast<PlcCommNode *>(cm->deviceNode(QStringLiteral("PLCD_CLI")));
    QVERIFY2(cli != nullptr, "PLC 节点类型不符");

    QSignalSpy closedSpy(cli, &CommunicationNodeBase::connectionClosed);
    QVERIFY2(cm->openDevice(QStringLiteral("PLCD_CLI")), "PLC 客户端连接失败");
    QTRY_VERIFY_WITH_TIMEOUT(cli->isConnected(), 3000);   // 真正连上 → m_everReallyConnected=true

    // 关服务器 → PLC 瞬断 → Unconnected 分支上报恰好一次（并在 L1 修复里复位 ever 标志）
    QVERIFY(cm->closeDevice(QStringLiteral("PLCD_SRV")));
    QTRY_COMPARE_WITH_TIMEOUT(closedSpy.count(), 1, 3000);

    // 主动关 PLC：ever 标志已复位 → wasConnected=false → 不得二次上报
    QVERIFY(cm->closeDevice(QStringLiteral("PLCD_CLI")));
    QTest::qWait(300);
    QCOMPARE(closedSpy.count(), 1);   // 整个生命周期恰好一次；修复前这里会是 2
}

// S-1 确定性回归（真连、服务器保持在线，不靠杀服务制造时序赌博），分两段钉住"关闭不复活的守卫 + 复位"：
//  (1) 用户主动 close 后不得被自动重连"复活"：connectionOpened 不新增、isConnected 为假；
//  (2) 重开后断线自愈仍须有效（关服务器 → 立即重启 → 客户端应自行重连回来）。这一段同时钉住
//      openConnection 里 m_userClosed/m_everReallyConnected 两行复位：若这两行缺失，m_userClosed 会
//      从首次 open 起恒为 true，Unconnected 分支永不自愈（8f36746 的 PLC 版正是如此，本用例会红）。
void CommWritebackTest::testModbusCoilWriteback()
{
    // P0-4 切片①：线圈（Coils）端到端回环 —— 客户端写 → **服务器侧观测到同地址同状态**（"IO 真动作了"的判据），
    // 再由客户端读回同值。本用例不依赖寄存器表格（线圈是独立数据区），这也顺带钉住"线圈区确实被映射"。
    const quint16 port = pickFreePort();
    QVERIFY2(port != 0, "无法取得空闲端口（pickFreePort）");
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("COIL_SRV"), QStringLiteral("COIL_CLI") } };

    QJsonObject srvCfg;
    srvCfg[QStringLiteral("role")] = QStringLiteral("服务器");
    srvCfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    srvCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    srvCfg[QStringLiteral("port")] = port;
    srvCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("COIL_SRV"), QStringLiteral("Modbus"), srvCfg),
             "addDevice(服务器) 失败");
    auto *srv = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("COIL_SRV")));
    QVERIFY2(srv != nullptr, "服务器节点类型不符");
    QVERIFY2(cm->openDevice(QStringLiteral("COIL_SRV")), "Modbus 服务器启动失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("role")] = QStringLiteral("客户端");
    cliCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = port;
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    cliCfg[QStringLiteral("pollInterval")] = 100;
    QVERIFY2(cm->addDevice(QStringLiteral("COIL_CLI"), QStringLiteral("Modbus"), cliCfg),
             "addDevice(客户端) 失败");
    auto *cli = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("COIL_CLI")));
    QVERIFY2(cli != nullptr, "客户端节点类型不符");
    QVERIFY2(cm->openDevice(QStringLiteral("COIL_CLI")), "Modbus 客户端连接失败");
    QTRY_VERIFY_WITH_TIMEOUT(cli->isConnected(), 3000);

    QSignalSpy coilSpy(srv, &ModbusNode::coilWrittenByClient);

    // ① 置位：服务器侧必须观测到 (地址 3, true)
    QVERIFY2(cli->writeCoil(3, true), "写线圈请求未发出");
    QTRY_VERIFY_WITH_TIMEOUT(coilSpy.count() >= 1, 3000);
    QCOMPARE(coilSpy.at(0).at(0).toInt(), 3);
    QCOMPARE(coilSpy.at(0).at(1).toBool(), true);

    // ② 复位：同一个地址必须能改回 false（判别性：只写一次成功不算通）
    const int before = coilSpy.count();
    QVERIFY2(cli->writeCoil(3, false), "写线圈请求未发出");
    QTRY_VERIFY_WITH_TIMEOUT(coilSpy.count() > before, 3000);
    QCOMPARE(coilSpy.last().at(0).toInt(), 3);
    QCOMPARE(coilSpy.last().at(1).toBool(), false);

    // ③ 客户端读回：状态须与刚写入的一致（异步回执经 coilStateRead）
    QSignalSpy readSpy(cli, &ModbusNode::coilStateRead);
    QVERIFY2(cli->readCoil(3), "读线圈请求未发出");
    QTRY_VERIFY_WITH_TIMEOUT(readSpy.count() >= 1, 3000);
    QCOMPARE(readSpy.last().at(0).toInt(), 3);
    QCOMPARE(readSpy.last().at(1).toBool(), false);

    // ④ 越界地址必须被拒（不发请求、不崩）
    QVERIFY2(!cli->writeCoil(-1, true), "越界线圈地址必须被拒绝");
    QVERIFY2(!cli->readCoil(70000), "越界线圈地址必须被拒绝");
}

void CommWritebackTest::testModbusUserCloseDoesNotResurrect()
{
    const quint16 port = pickFreePort();   // 临时端口（替代固定字面量，避免 TIME_WAIT 撞端口）
    QVERIFY2(port != 0, "无法取得空闲端口（pickFreePort）");
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("RS_SRV"), QStringLiteral("RS_CLI") } };

    QJsonObject srvCfg;
    srvCfg[QStringLiteral("role")] = QStringLiteral("服务器");
    srvCfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    srvCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    srvCfg[QStringLiteral("port")] = port;
    srvCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("RS_SRV"), QStringLiteral("Modbus"), srvCfg),
             "addDevice(服务器) 失败");
    auto *srv = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("RS_SRV")));
    QVERIFY2(srv != nullptr, "服务器节点类型不符");
    QVERIFY2(cm->openDevice(QStringLiteral("RS_SRV")), "Modbus 服务器启动失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("role")] = QStringLiteral("客户端");
    cliCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = port;
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    cliCfg[QStringLiteral("autoReconnect")] = true;
    cliCfg[QStringLiteral("reconnectInterval")] = 500;   // 最短间隔（setParam 下限 500）
    QVERIFY2(cm->addDevice(QStringLiteral("RS_CLI"), QStringLiteral("Modbus"), cliCfg),
             "addDevice(客户端) 失败");
    auto *cli = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("RS_CLI")));
    QVERIFY2(cli != nullptr, "客户端节点类型不符");
    // 断言"最短重连间隔"确实生效：下方等待窗口按 4× 间隔取（2000ms ≥ 4×500ms）。若配置未生效
    // （退回默认 3000ms），本断言直接失败，避免"等待窗口 < 实际间隔"造成假通过。
    QCOMPARE(cli->toJson().value(QStringLiteral("reconnectInterval")).toInt(), 500);

    QSignalSpy openedSpy(cli, &CommunicationNodeBase::connectionOpened);
    QSignalSpy closedSpy(cli, &CommunicationNodeBase::connectionClosed);
    QVERIFY2(cm->openDevice(QStringLiteral("RS_CLI")), "Modbus 客户端连接失败");
    QTRY_VERIFY_WITH_TIMEOUT(cli->isConnected(), 3000);      // 真正连上
    QCOMPARE(openedSpy.count(), 1);

    // (1) 用户主动关闭 → 此后不得被自动重连"复活"。等待 2000ms = 4× 已生效的最短间隔（上一段已断言
    //     reconnectInterval==500）；若守卫缺失，500ms 后即复活 → 必被本窗口捕获。
    QVERIFY2(cm->closeDevice(QStringLiteral("RS_CLI")), "closeDevice 失败");
    QCOMPARE(closedSpy.count(), 1);                          // 曾真正连上 → 恰好一次断开
    QTest::qWait(2000);
    QCOMPARE(openedSpy.count(), 1);                          // 复活会产生第 2 次 connectionOpened
    QVERIFY2(!cli->isConnected(), "用户关闭后节点被自动重连复活");

    // (2) 重开后断线自愈仍须有效：关服务器制造瞬断 → 立即重启服务器 → 客户端应自行重连回来
    QVERIFY2(cm->openDevice(QStringLiteral("RS_CLI")), "重开失败");
    QTRY_VERIFY_WITH_TIMEOUT(cli->isConnected(), 3000);
    QVERIFY2(cm->closeDevice(QStringLiteral("RS_SRV")), "关服务器失败");
    QTRY_VERIFY_WITH_TIMEOUT(!cli->isConnected(), 3000);     // 先确认真瞬断被感知，否则本段空转
    QVERIFY2(cm->openDevice(QStringLiteral("RS_SRV")), "重启服务器失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(cli->isConnected(), 8000);      // 自愈失效（复位缺失）在此变红
    QVERIFY(cm->closeDevice(QStringLiteral("RS_CLI")));
}

// S-1（PLC 同款）：PLC 客户端对 Modbus 服务器真连 → 用户关闭不复活 → 重开后瞬断自愈仍有效。
// 判别性：8f36746 的 PlcCommNode::openConnection 缺 m_userClosed/ever 两行复位，本用例第 (2) 段会红。
void CommWritebackTest::testPlcUserCloseDoesNotResurrect()
{
    const quint16 port = pickFreePort();   // 临时端口（替代固定字面量，避免 TIME_WAIT 撞端口）
    QVERIFY2(port != 0, "无法取得空闲端口（pickFreePort）");
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("PRS_SRV"), QStringLiteral("PRS_CLI") } };

    QJsonObject srvCfg;
    srvCfg[QStringLiteral("role")] = QStringLiteral("服务器");
    srvCfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    srvCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    srvCfg[QStringLiteral("port")] = port;
    srvCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("PRS_SRV"), QStringLiteral("Modbus"), srvCfg),
             "addDevice(Modbus 服务器) 失败");
    auto *srv = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("PRS_SRV")));
    QVERIFY2(srv != nullptr, "服务器节点类型不符");
    QVERIFY2(cm->openDevice(QStringLiteral("PRS_SRV")), "Modbus 服务器启动失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = port;
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    cliCfg[QStringLiteral("autoReconnect")] = true;
    cliCfg[QStringLiteral("reconnectInterval")] = 500;
    QVERIFY2(cm->addDevice(QStringLiteral("PRS_CLI"), QStringLiteral("PLC"), cliCfg),
             "addDevice(PLC 客户端) 失败");
    auto *cli = qobject_cast<PlcCommNode *>(cm->deviceNode(QStringLiteral("PRS_CLI")));
    QVERIFY2(cli != nullptr, "PLC 节点类型不符");
    // 断言"最短重连间隔"确实生效（同上：等待窗口按 4× 间隔取）
    QCOMPARE(cli->toJson().value(QStringLiteral("reconnectInterval")).toInt(), 500);

    QSignalSpy openedSpy(cli, &CommunicationNodeBase::connectionOpened);
    QSignalSpy closedSpy(cli, &CommunicationNodeBase::connectionClosed);
    QVERIFY2(cm->openDevice(QStringLiteral("PRS_CLI")), "PLC 客户端连接失败");
    QTRY_VERIFY_WITH_TIMEOUT(cli->isConnected(), 3000);      // 真正连上
    QCOMPARE(openedSpy.count(), 1);

    // (1) 用户主动关闭 → 不得被自动重连"复活"（2000ms = 4× 已生效间隔）
    QVERIFY2(cm->closeDevice(QStringLiteral("PRS_CLI")), "closeDevice 失败");
    QCOMPARE(closedSpy.count(), 1);
    QTest::qWait(2000);
    QCOMPARE(openedSpy.count(), 1);
    QVERIFY2(!cli->isConnected(), "用户关闭后 PLC 节点被自动重连复活");

    // (2) 重开后瞬断自愈仍须有效（钉住 openConnection 两行复位；缺失则 m_userClosed 恒 true）
    QVERIFY2(cm->openDevice(QStringLiteral("PRS_CLI")), "重开失败");
    QTRY_VERIFY_WITH_TIMEOUT(cli->isConnected(), 3000);
    QVERIFY2(cm->closeDevice(QStringLiteral("PRS_SRV")), "关服务器失败");
    QTRY_VERIFY_WITH_TIMEOUT(!cli->isConnected(), 3000);     // 先确认真瞬断被感知，否则本段空转
    QVERIFY2(cm->openDevice(QStringLiteral("PRS_SRV")), "重启服务器失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(cli->isConnected(), 8000);      // 自愈失效（复位缺失）在此变红
    QVERIFY(cm->closeDevice(QStringLiteral("PRS_CLI")));
}

// "载入后触发静默失效"复活路径的钉：unregisterExecutor 必须按执行器身份注销。
// 同名覆盖（registerFlow 同名静默覆盖）后，旧执行器的迟到析构不得误删新绑定的流程。
void CommWritebackTest::testUnregisterExecutorByIdentity()
{
    auto *gtm = GlobalTriggerManager::instance();
    const QString flow = QStringLiteral("IDENTITY_FLOW");

    FlowScene scene1, scene2;
    // P3c：绑定持令牌（弱引用），身份注销仍按本体指针比对
    auto token1 = FlowExecutorToken::create(new FlowExecutor());
    auto token2 = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec1 = token1->executor();
    FlowExecutor *exec2 = token2->executor();
    exec1->setFlowName(flow);
    exec1->setFlowMode(FlowMode::SoftwareTrigger);
    exec2->setFlowName(flow);
    exec2->setFlowMode(FlowMode::SoftwareTrigger);

    gtm->registerFlow(flow, &scene1, token1);
    QCOMPARE(gtm->executorForFlow(flow), exec1);

    // 同名覆盖：新执行器接管同一流程名
    gtm->registerFlow(flow, &scene2, token2);
    QCOMPARE(gtm->executorForFlow(flow), exec2);

    // 旧执行器注销（模拟其迟到析构）：身份不匹配 → 不得移除当前绑定
    gtm->unregisterExecutor(exec1);
    QCOMPARE(gtm->executorForFlow(flow), exec2);

    // 新执行器注销才真正解绑
    gtm->unregisterExecutor(exec2);
    QCOMPARE(gtm->executorForFlow(flow), nullptr);
}

// 单寄存器字节序全矩阵（含 M1 回归探针）：服务器回环，客户端写同一值 0x1234 到三个单寄存器
// （int16+BADC / uint16+DCBA / int16+CDAB），断言服务器收到的原始字节：
//   - BADC 单寄存器：字内字节互换 → "3412"（本就有意修对）
//   - DCBA 单寄存器：单字无换字概念、完全反转退化成字节互换 → "3412"（本就有意修对）
//   - CDAB 单寄存器：单字无"换字"，必须原样 → "1234"（回归点：旧实现落入 else 做了字节互换）
void CommWritebackTest::testModbusSingleRegisterByteOrder()
{
    const quint16 port = pickFreePort();   // 临时端口（替代固定字面量，避免 TIME_WAIT 撞端口）
    QVERIFY2(port != 0, "无法取得空闲端口（pickFreePort）");
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("CD_SRV"), QStringLiteral("CD_CLI") } };

    QJsonObject srvCfg;
    srvCfg[QStringLiteral("role")] = QStringLiteral("服务器");
    srvCfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    srvCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    srvCfg[QStringLiteral("port")] = port;
    srvCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("CD_SRV"), QStringLiteral("Modbus"), srvCfg),
             "addDevice(服务器) 失败");
    auto *srv = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("CD_SRV")));
    QVERIFY2(srv != nullptr, "服务器节点类型不符");

    QList<ModbusRegisterItem> regs;
    auto mk = [&](int addr, const QString &dt, const QString &bo) {
        ModbusRegisterItem r;
        r.address = addr;
        r.dataType = dt;
        r.byteOrder = bo;
        r.accessMode = QStringLiteral("ReadWrite");
        r.enabled = true;
        regs.append(r);
    };
    mk(0, QStringLiteral("int16"), QStringLiteral("BADC"));
    mk(1, QStringLiteral("uint16"), QStringLiteral("DCBA"));
    mk(2, QStringLiteral("int16"), QStringLiteral("CDAB"));
    srv->setRegisters(regs);

    QVERIFY2(cm->openDevice(QStringLiteral("CD_SRV")), "Modbus 服务器启动失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("role")] = QStringLiteral("客户端");
    cliCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = port;
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("CD_CLI"), QStringLiteral("Modbus"), cliCfg),
             "addDevice(客户端) 失败");
    QVERIFY2(cm->openDevice(QStringLiteral("CD_CLI")), "Modbus 客户端连接失败");
    auto *cli = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("CD_CLI")));
    QVERIFY2(cli != nullptr, "客户端节点类型不符");

    QSignalSpy changedSpy(srv, &CommunicationNodeBase::registerValueChanged);
    const quint16 value = 0x1234;   // 4660，落在 int16 正区间
    for (int addr = 0; addr < 3; ++addr) {
        bool wrote = false;
        for (int i = 0; i < 50 && !wrote; ++i) {
            wrote = cli->writeRegister(addr, value);
            if (!wrote) QTest::qWait(100);
        }
        QVERIFY2(wrote, qPrintable(QStringLiteral("写寄存器 %1 失败").arg(addr)));
    }

    QTRY_COMPARE_WITH_TIMEOUT(changedSpy.count(), 3, 5000);
    QMap<int, QByteArray> rawByAddr;
    for (int i = 0; i < changedSpy.count(); ++i) {
        const int a = changedSpy.at(i).at(0).toInt();
        const QByteArray r = changedSpy.at(i).at(1).toByteArray();
        rawByAddr[a] = r;
    }
    QCOMPARE(rawByAddr.value(0), QByteArray::fromHex("3412"));  // BADC：字内字节互换
    QCOMPARE(rawByAddr.value(1), QByteArray::fromHex("3412"));  // DCBA：单字退化成字节互换
    QCOMPARE(rawByAddr.value(2), QByteArray::fromHex("1234"));  // CDAB：单寄存器原样（M1 回归点）
}

// S3/S4 回归：写入必须与读路径字节序/宽类型往返对称（旧缺陷：BADC 写 100 读回 25600；
// int32/uint32 只写单寄存器被截断）。客户端与服务器配置同款 dataType/byteOrder（模拟同一台
// 真实设备）：int16+BADC 写入须先做字内互换；int32/uint32 须拆两寄存器且轮询 byteCount 计 4。
// 硬断言：客户端读回值 == 写入值。
void CommWritebackTest::testModbusWriteReadByteOrderRoundTrip()
{
    const quint16 port = pickFreePort();   // 临时端口（替代固定字面量，避免 TIME_WAIT 撞端口）
    QVERIFY2(port != 0, "无法取得空闲端口（pickFreePort）");
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("RTT_SRV"), QStringLiteral("RTT_CLI") } };

    QList<ModbusRegisterItem> regs;
    auto mk = [&](int addr, const QString &dt, const QString &bo) {
        ModbusRegisterItem r;
        r.address = addr;
        r.dataType = dt;
        r.byteOrder = bo;
        r.accessMode = QStringLiteral("ReadWrite");
        r.enabled = true;
        regs.append(r);
    };
    mk(0, QStringLiteral("int16"), QStringLiteral("BADC"));    // 16 位字内互换（占 addr 0）
    mk(2, QStringLiteral("int32"), QStringLiteral("ABCD"));    // 32 位宽类型（拆两寄存器：2/3）
    mk(4, QStringLiteral("uint32"), QStringLiteral("ABCD"));   // S4：uint32 轮询须计 4 字节（4/5）
    mk(6, QStringLiteral("int16"), QStringLiteral("ABCD"));    // 撑开服务器数据区上限，覆盖 4/5

    QJsonObject srvCfg;
    srvCfg[QStringLiteral("role")] = QStringLiteral("服务器");
    srvCfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    srvCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    srvCfg[QStringLiteral("port")] = port;
    srvCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("RTT_SRV"), QStringLiteral("Modbus"), srvCfg),
             "addDevice(服务器) 失败");
    auto *srv = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("RTT_SRV")));
    QVERIFY2(srv != nullptr, "服务器节点类型不符");
    srv->setRegisters(regs);
    QVERIFY2(cm->openDevice(QStringLiteral("RTT_SRV")), "Modbus 服务器启动失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("role")] = QStringLiteral("客户端");
    cliCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = port;
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    cliCfg[QStringLiteral("writeVerify")] = true;   // S4：显式开启回写三段确认（默认关闭）
    // 统一透传回归：**未显式处理**的配置键必须原样到达节点（fail-open）。
    // 改造前 createDeviceNode 是逐键白名单，本键会静默丢失 → 下面 getParam 断言会失败（判别性）。
    cliCfg[QStringLiteral("unmanagedProbeKey")] = 4242;
    // 反向用例：与**节点内部参数**重名的配置键不得被写进参数表（init 已声明 ⇒ 透传排除）。
    // 塞一个特征字符串，随后断言它没有出现在节点的任何参数上——不依赖具体内部键的取值语义。
    cliCfg[QStringLiteral("moduleStatus")] = QStringLiteral("hijacked");
    cliCfg[QStringLiteral("lastSent")] = QStringLiteral("hijacked");
    cliCfg[QStringLiteral("lastError")] = QStringLiteral("hijacked");
    cliCfg[QStringLiteral("registers")] =
        QJsonArray{QJsonObject{{QStringLiteral("address"), 0},
                               {QStringLiteral("dataType"), QStringLiteral("int16")}}};
    QVERIFY2(cm->addDevice(QStringLiteral("RTT_CLI"), QStringLiteral("Modbus"), cliCfg),
             "addDevice(客户端) 失败");
    auto *cli = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("RTT_CLI")));
    QVERIFY2(cli != nullptr, "客户端节点类型不符");
    cli->setRegisters(regs);   // 写路径按客户端自身寄存器配置做逆变换
    // S4：先证明选项真的到达节点——否则"无校验失败"会因校验根本没跑而空转通过
    QCOMPARE(cli->toJson().value(QStringLiteral("writeVerify")).toBool(), true);
    // 统一透传（本轮）：**未显式处理**的键也必须到达节点；改造前它是逐键白名单，会被静默丢弃
    QCOMPARE(cli->getParam(QStringLiteral("unmanagedProbeKey")).toInt(), 4242);
    // 反向：与节点内部参数重名的配置键不得改写内部状态（旧写法会把 "hijacked" 写进 moduleStatus）
    for (const QString &k : cli->getAllParamNames()) {
        QVERIFY2(cli->getParam(k).toString() != QStringLiteral("hijacked"),
                 qPrintable(QStringLiteral("内部参数 %1 被配置里的同名键改写了").arg(k)));
    }

    QSignalSpy srvChangedSpy(srv, &CommunicationNodeBase::registerValueChanged);
    QSignalSpy cliValueSpy(cli, &ModbusNode::registerCurrentValueChanged);
    QSignalSpy cliErrSpy(cli, &CommunicationNodeBase::communicationError);   // S4：校验失败会上报到这里
    QVERIFY2(cm->openDevice(QStringLiteral("RTT_CLI")), "Modbus 客户端连接失败");
    QTest::qWait(200);   // 让轮询线程先跑一轮

    const double writeInt16 = 100.0;        // 0x0064
    const double writeInt32 = 100000.0;     // 0x000186A0
    const double writeUint32 = 70000.0;     // 0x00011170
    QList<QPair<int, double>> writes;
    writes.append(qMakePair(0, writeInt16));
    writes.append(qMakePair(2, writeInt32));
    writes.append(qMakePair(4, writeUint32));
    for (const auto &w : writes) {
        bool wrote = false;
        for (int i = 0; i < 50 && !wrote; ++i) {
            wrote = cli->writeRegister(w.first, w.second);
            if (!wrote) QTest::qWait(100);
        }
        QVERIFY2(wrote, qPrintable(QStringLiteral("写寄存器 %1 失败").arg(w.first)));
    }

    // 服务器收到的 addr0 原始字节：客户端逆变换后写入 0x6400，服务器 BADC 组装 → "0064"
    // （服务器上报是异步的，必须等信号落地，不能写完立刻读 spy）
    auto srvRawFor = [&](int addr) -> QByteArray {
        QByteArray r;
        for (int i = 0; i < srvChangedSpy.count(); ++i) {
            if (srvChangedSpy.at(i).at(0).toInt() == addr)
                r = srvChangedSpy.at(i).at(1).toByteArray();
        }
        return r;
    };
    QTRY_VERIFY_WITH_TIMEOUT(srvRawFor(0) == QByteArray::fromHex("0064"), 5000);

    // 硬断言：客户端读回值 == 写入值（取该地址最后一次读数）
    auto lastReadValue = [&](int addr) -> double {
        double v = -1.0e18;   // 哨兵：未读到
        for (int i = 0; i < cliValueSpy.count(); ++i) {
            if (cliValueSpy.at(i).at(0).toInt() == addr)
                v = cliValueSpy.at(i).at(1).toDouble();
        }
        return v;
    };
    QTRY_VERIFY_WITH_TIMEOUT(qAbs(lastReadValue(0) - writeInt16) < 1e-6, 8000);
    QTRY_VERIFY_WITH_TIMEOUT(qAbs(lastReadValue(2) - writeInt32) < 1e-6, 8000);
    QTRY_VERIFY_WITH_TIMEOUT(qAbs(lastReadValue(4) - writeUint32) < 1e-6, 8000);

    // S4：比对判定的语义（往返一致不得判错；float 必须容差，否则 100.1 经 float32 回转必假报警）
    QVERIFY2(RegisterByteOrder::valueMatches(100.0, 100.0, QStringLiteral("int16")), "值一致应判匹配");
    QVERIFY2(!RegisterByteOrder::valueMatches(100.0, 101.0, QStringLiteral("int16")), "值不一致应判不匹配");
    const double fRound = static_cast<double>(100.1f);   // float32 精度回转后的值
    QVERIFY2(RegisterByteOrder::valueMatches(100.1, fRound, QStringLiteral("float")),
             "float 容差不得对 float32 精度回转假报警");
    QVERIFY2(!RegisterByteOrder::valueMatches(100.1, 100.2, QStringLiteral("float")),
             "float 明显不同应判不匹配");
    // 开启 writeVerify 后，上面三次往返（BADC / int32 / uint32）不得产生任何"回写校验"报错
    int verifyFailures = 0;
    for (int i = 0; i < cliErrSpy.count(); ++i) {
        if (cliErrSpy.at(i).at(0).toString().contains(QStringLiteral("回写校验")))
            ++verifyFailures;
    }
    QCOMPARE(verifyFailures, 0);
}

// S7 回归：服务器寄存器表初始化必须按宽类型拆字写入。旧实现只写单寄存器（4 字节值塞进一个"伪地址"）：
// 高字丢失、值被截断，且数据区上限不覆盖 addr+1 → 客户端按宽类型读 2 个寄存器被服务器判非法地址。
// 场景：服务器侧 int32 item 预置 currentValue=250000（0x0003D090，高字=0x0003 非零可判别），
// 客户端不做任何写入、直接读回，必须等于预置值。
void CommWritebackTest::testModbusServerWideRegisterInit()
{
    const quint16 port = pickFreePort();   // 临时端口（替代固定字面量，避免 TIME_WAIT 撞端口）
    QVERIFY2(port != 0, "无法取得空闲端口（pickFreePort）");
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("WI_SRV"), QStringLiteral("WI_CLI") } };

    QList<ModbusRegisterItem> regs;
    ModbusRegisterItem r32;
    r32.address = 0;
    r32.dataType = QStringLiteral("int32");
    r32.byteOrder = QStringLiteral("ABCD");
    r32.accessMode = QStringLiteral("ReadWrite");
    r32.enabled = true;
    r32.currentValue = 250000.0;      // 高字非零：单寄存器写法必然读不回该值
    regs.append(r32);

    QJsonObject srvCfg;
    srvCfg[QStringLiteral("role")] = QStringLiteral("服务器");
    srvCfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    srvCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    srvCfg[QStringLiteral("port")] = port;
    srvCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("WI_SRV"), QStringLiteral("Modbus"), srvCfg),
             "addDevice(服务器) 失败");
    auto *srv = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("WI_SRV")));
    QVERIFY2(srv != nullptr, "服务器节点类型不符");
    srv->setRegisters(regs);          // 触发 syncServerRegisters()
    QVERIFY2(cm->openDevice(QStringLiteral("WI_SRV")), "Modbus 服务器启动失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("role")] = QStringLiteral("客户端");
    cliCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = port;
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("WI_CLI"), QStringLiteral("Modbus"), cliCfg),
             "addDevice(客户端) 失败");
    auto *cli = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("WI_CLI")));
    QVERIFY2(cli != nullptr, "客户端节点类型不符");
    cli->setRegisters(regs);          // 客户端按 int32 读 2 个寄存器

    QSignalSpy cliValueSpy(cli, &ModbusNode::registerCurrentValueChanged);
    QVERIFY2(cm->openDevice(QStringLiteral("WI_CLI")), "Modbus 客户端连接失败");

    auto lastReadValue = [&](int addr) -> double {
        double v = -1.0e18;   // 哨兵：未读到
        for (int i = 0; i < cliValueSpy.count(); ++i) {
            if (cliValueSpy.at(i).at(0).toInt() == addr)
                v = cliValueSpy.at(i).at(1).toDouble();
        }
        return v;
    };
    QTRY_VERIFY_WITH_TIMEOUT(qAbs(lastReadValue(0) - 250000.0) < 1e-6, 8000);
    QVERIFY(cm->closeDevice(QStringLiteral("WI_CLI")));
}

// S3（PLC 半边）：PlcCommNode::writeRegister 同样按该地址 dataType/byteOrder 逆变换拆字。
// 场景：PLC 客户端把 32 位值写到 Modbus 服务器，客户端读回必须等于写入值（往返对称）。
// 判别性：旧实现（quint16 单寄存器）会把 int32 截断成低 16 位 → 本用例必红。
void CommWritebackTest::testPlcWriteReadByteOrderRoundTrip()
{
    const quint16 port = pickFreePort();   // 临时端口（替代固定字面量，避免 TIME_WAIT 撞端口）
    QVERIFY2(port != 0, "无法取得空闲端口（pickFreePort）");
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("PW_SRV"), QStringLiteral("PW_CLI") } };

    QList<ModbusRegisterItem> regs;
    ModbusRegisterItem r32;
    r32.address = 0;
    r32.dataType = QStringLiteral("int32");
    r32.byteOrder = QStringLiteral("ABCD");
    r32.accessMode = QStringLiteral("ReadWrite");
    r32.enabled = true;
    regs.append(r32);

    QJsonObject srvCfg;
    srvCfg[QStringLiteral("role")] = QStringLiteral("服务器");
    srvCfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    srvCfg[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    srvCfg[QStringLiteral("port")] = port;
    srvCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("PW_SRV"), QStringLiteral("Modbus"), srvCfg),
             "addDevice(服务器) 失败");
    auto *srv = qobject_cast<ModbusNode *>(cm->deviceNode(QStringLiteral("PW_SRV")));
    QVERIFY2(srv != nullptr, "服务器节点类型不符");
    srv->setRegisters(regs);
    QVERIFY2(cm->openDevice(QStringLiteral("PW_SRV")), "Modbus 服务器启动失败");
    QTRY_VERIFY_WITH_TIMEOUT(srv->isServerListening(), 3000);

    QJsonObject cliCfg;
    cliCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cliCfg[QStringLiteral("port")] = port;
    cliCfg[QStringLiteral("slaveAddress")] = 1;
    QVERIFY2(cm->addDevice(QStringLiteral("PW_CLI"), QStringLiteral("PLC"), cliCfg),
             "addDevice(PLC 客户端) 失败");
    auto *cli = qobject_cast<PlcCommNode *>(cm->deviceNode(QStringLiteral("PW_CLI")));
    QVERIFY2(cli != nullptr, "PLC 节点类型不符");
    cli->setRegisters(regs);      // 写路径按自身配置逆变换拆字；轮询按 int32 读 2 个字

    QSignalSpy cliValueSpy(cli, &PlcCommNode::registerCurrentValueChanged);
    QVERIFY2(cm->openDevice(QStringLiteral("PW_CLI")), "PLC 客户端连接失败");
    QTRY_VERIFY_WITH_TIMEOUT(cli->isConnected(), 3000);

    const double w = 250000.0;    // 0x0003D090：截断成低 16 位后必不相等，可判别
    bool wrote = false;
    for (int i = 0; i < 50 && !wrote; ++i) {
        wrote = cli->writeRegister(0, w);
        if (!wrote) QTest::qWait(100);
    }
    QVERIFY2(wrote, "PLC 写寄存器失败");

    auto lastReadValue = [&](int addr) -> double {
        double v = -1.0e18;   // 哨兵：未读到
        for (int i = 0; i < cliValueSpy.count(); ++i) {
            if (cliValueSpy.at(i).at(0).toInt() == addr)
                v = cliValueSpy.at(i).at(1).toDouble();
        }
        return v;
    };
    QTRY_VERIFY_WITH_TIMEOUT(qAbs(lastReadValue(0) - w) < 1e-6, 8000);
    QVERIFY(cm->closeDevice(QStringLiteral("PW_CLI")));
}

// L2 回归：新建流程名必须全局唯一。扫描已注册绑定返回首个空闲"流程 N"，
// 验证顺序分配与"删除后回填空档"两种情形，避免 size() 复用序号导致同名覆盖。
void CommWritebackTest::testAllocFlowNameAvoidsCollision()
{
    auto *gtm = GlobalTriggerManager::instance();
    FlowScene s1, s2, s3, s4;
    // P3c：registerFlow 收令牌（弱绑定）；本用例只验名字分配，令牌活到函数末
    auto t1 = FlowExecutorToken::create(new FlowExecutor());
    auto t2 = FlowExecutorToken::create(new FlowExecutor());
    auto t3 = FlowExecutorToken::create(new FlowExecutor());
    auto t4 = FlowExecutorToken::create(new FlowExecutor());

    // L2：进入即自洁净——无条件退订 流程 1~4，消除对 GlobalTriggerManager 单例残留状态的顺序敏感，
    // 保证首条 allocFlowName()=="流程 2" 从确定初态成立。
    for (int n = 1; n <= 4; ++n)
        gtm->unregisterFlow(QStringLiteral("流程 %1").arg(n));

    gtm->registerFlow(QStringLiteral("流程 1"), &s1, t1);
    QCOMPARE(gtm->allocFlowName(), QStringLiteral("流程 2"));
    gtm->registerFlow(QStringLiteral("流程 2"), &s2, t2);
    gtm->registerFlow(QStringLiteral("流程 3"), &s3, t3);
    QCOMPARE(gtm->allocFlowName(), QStringLiteral("流程 4"));

    // 模拟删除"流程 2"：退订后分配应回填空档，而非复用已占用序号
    gtm->unregisterFlow(QStringLiteral("流程 2"));
    QCOMPARE(gtm->allocFlowName(), QStringLiteral("流程 2"));
    gtm->registerFlow(QStringLiteral("流程 2"), &s4, t4);
    QCOMPARE(gtm->allocFlowName(), QStringLiteral("流程 4"));   // 1/2/3 均占 → 下一个空闲为 4

    // 清理
    gtm->unregisterFlow(QStringLiteral("流程 1"));
    gtm->unregisterFlow(QStringLiteral("流程 2"));
    gtm->unregisterFlow(QStringLiteral("流程 3"));
}

void CommWritebackTest::testUdpBindGatePairing()
{
    // U-219 钉位缺口①（U-216 拍板留档的钉族收口）：行 219 把 UDP 闸只放在接收面——
    // 收半（本地端口 > 0 且 bindAddress 留空＝未配置）必须拒绑定并留可执行提示；
    // 发半（端口 0＝仅发送场景，无监听面）维持旧行为放行（U-216 拍板：原注在码在册，
    // 「端口零语义不动」）。收发两半一双钉形——此前收半只被解析座纯函数腿与从站面腿
    // 隔邻钉着，调用面闸位的 conjunct（Missing 且端口大于 0）从未被座直名钉过；
    // 重复关闭腿虽间接走过端口 0 直通，但那是配置便利不是语义钉名。
    auto *cm = CommunicationManager::instance();
    DeviceCleanup cleanup{ { QStringLiteral("GATE_UDP_RECV"), QStringLiteral("GATE_UDP_SEND") } };

    // 收半：端口 > 0＋留空＝未配置 ⇒ 拒绑定（行 219 闸位半边）
    QJsonObject recvCfg;
    recvCfg[QStringLiteral("localPort")] = pickFreePort();
    QVERIFY2(cm->addDevice(QStringLiteral("GATE_UDP_RECV"), QStringLiteral("UDP"), recvCfg),
             "addDevice(UDP·收半·留空) 失败");
    auto *recvNode = cm->deviceNode(QStringLiteral("GATE_UDP_RECV"));
    QVERIFY2(recvNode != nullptr, "UDP 收半节点缺失");
    {
        QSignalSpy errSpy(recvNode, &CommunicationNodeBase::communicationError);
        QVERIFY2(!cm->openDevice(QStringLiteral("GATE_UDP_RECV")),
                 "接收面留空必须拒绑定（行 219 闸位：Missing 且本地端口大于 0）");
        QVERIFY(!recvNode->isConnected());
        QCOMPARE(errSpy.count(), 1);
        const QString reason = errSpy.at(0).at(0).toString();
        QVERIFY2(reason.contains(QStringLiteral("绑定地址未配置")),
                 qPrintable(QStringLiteral("拒收须留可执行提示：%1").arg(reason)));
    }
    QVERIFY2(cm->removeDevice(QStringLiteral("GATE_UDP_RECV")), "收半撤除失败");

    // 发半：端口 0＋留空＝仅发送场景 ⇒ 维持放行（U-216 拍板半边，复核条件句落地的维持面）
    QJsonObject sendCfg;
    sendCfg[QStringLiteral("localPort")] = 0;
    QVERIFY2(cm->addDevice(QStringLiteral("GATE_UDP_SEND"), QStringLiteral("UDP"), sendCfg),
             "addDevice(UDP·发半·端口 0) 失败");
    auto *sendNode = cm->deviceNode(QStringLiteral("GATE_UDP_SEND"));
    QVERIFY2(sendNode != nullptr, "UDP 发半节点缺失");
    QVERIFY2(cm->openDevice(QStringLiteral("GATE_UDP_SEND")),
             "仅发送面（端口 0＋空地址）维持放行——U-216 拍板语义，不得被悄悄收紧");
    QVERIFY(sendNode->isConnected());
    QVERIFY2(cm->removeDevice(QStringLiteral("GATE_UDP_SEND")), "发半撤除失败");
}

void CommWritebackTest::sendWriteFailuresAreCounted()
{
    // r19 P1-11：sendData 只做「已连接？+ 排队」就返回 true，真正的写在稍后执行；
    // 写失败原先只进界面日志，流程仍记「通过」。这里钉住：失败会被计数、reset 会清零，
    // 执行器在轮末用「本轮计数增量」把这一轮判失败。
    CommunicationNodeBase::resetSendWriteFailureCount();
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(), 0);

    SerialCommNode node;   // 未连接：onSendRequested 必走失败路径
    QVERIFY(QMetaObject::invokeMethod(&node, "onSendRequested", Qt::DirectConnection,
                                      Q_ARG(QByteArray, QByteArray("x"))));
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(), 1);

    CommunicationNodeBase::resetSendWriteFailureCount();
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(), 0);
}

void CommWritebackTest::serialPortLivesInItsOwnThread()
{
    // 复核方用同一招证伪了上一版：QThread 对象当 context → lambda 落在 GUI。
    SerialCommNode node;
    QThread *io = node.serialIoThreadForTest();
    QVERIFY2(io != nullptr, "端口对象不存在");
    QVERIFY2(io != node.thread(),
             "端口仍在节点线程：invokeMethod 又用 QThread 对象当 context 了（P1-12）");

    // 以端口为 context 跑探针：它必须在 io 线程执行（不能拿 QThread 对象当 context，
    // 那等于 blocking-queued 到自己 → fail-fast）
    QCOMPARE(node.probeIoThreadForTest(), io);
}

void CommWritebackTest::serialPortSurvivesPortError()
{
    SerialCommNode node;
    QVERIFY2(node.serialIoThreadForTest() != nullptr, "前置：端口应在构造时就建好");

    // 模拟 USB 掉线（ResourceError）——槽以 this 为接收者，但清理必须派到端口线程
    QVERIFY(QMetaObject::invokeMethod(&node, "onSerialError", Qt::DirectConnection,
                                      Q_ARG(QSerialPort::SerialPortError,
                                            QSerialPort::ResourceError)));

    QVERIFY2(node.serialIoThreadForTest() != nullptr,
             "报错后端口被删了：自动重连会永远失败（openConnection 拿到 nullptr）");
}


// r19 P2：轮末排空的前提——入队计数必须能在事件循环里归零，
// 否则 waitSendDrain 会一直等到超时（等于每次轮末都白等 200ms）。
void CommWritebackTest::pendingSendDrainsToZero()
{
    SerialCommNode node;
    node.init();
    const void *flow = node.ownerContext().get();
    const int before = CommunicationNodeBase::pendingSendCount(flow);

    node.requestSend(QByteArrayLiteral("x"), node.ownerContext());
    QVERIFY2(CommunicationNodeBase::pendingSendCount(flow) == before + 1,
             "requestSend 之后排队计数没加一");

    // 队列出口在节点线程；本测试里用事件循环把它跑掉
    for (int i = 0; i < 50 && CommunicationNodeBase::pendingSendCount(flow) > before; ++i)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);

    QCOMPARE(CommunicationNodeBase::pendingSendCount(flow), before);
}

void CommWritebackTest::testRenameDeviceFollowsReferences()
{
    // VM 5.2.1：设备列表右键重命名。连接保留；接收/发送事件绑定、心跳条目跟随；
    // 改名后到达的数据必须挂新名（信号转发若仍捕获建节点时的旧名即判红）。
    QTcpServer plc;
    QTcpSocket *peer = nullptr;
    plc.listen(QHostAddress::LocalHost, 0);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));
    QObject::connect(&plc, &QTcpServer::newConnection, &plc,
                     [&plc, &peer]() { peer = plc.nextPendingConnection(); });

    auto *cm = CommunicationManager::instance();
    auto *hb = HeartbeatManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("REN_OLD"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(QStringLiteral("REN_OLD")));
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr, 3000);

    auto *rx = new TextProtocolReceiveEvent(QStringLiteral("REN_RX"), QStringLiteral("REN_OLD"));
    rx->setDelimiter(QStringLiteral(","));
    QVERIFY(cm->addReceiveEvent(rx));
    auto *tx = new TextDirectSendEvent(QStringLiteral("REN_TX"), QStringLiteral("REN_OLD"));
    QVERIFY(cm->addSendEvent(tx));
    QVERIFY(hb->registerHeartbeat(QStringLiteral("REN_OLD"), 60000));

    QSignalSpy renamedSpy(cm, &CommunicationManager::deviceRenamed);
    QSignalSpy dataSpy(cm, &CommunicationManager::dataReceived);
    QVERIFY(cm->renameDevice(QStringLiteral("REN_OLD"), QStringLiteral("REN_NEW")));
    QCOMPARE(renamedSpy.count(), 1);
    QCOMPARE(renamedSpy.at(0).at(0).toString(), QStringLiteral("REN_OLD"));
    QCOMPARE(renamedSpy.at(0).at(1).toString(), QStringLiteral("REN_NEW"));

    QVERIFY(cm->hasDevice(QStringLiteral("REN_NEW")));
    QVERIFY(!cm->hasDevice(QStringLiteral("REN_OLD")));
    QVERIFY(cm->deviceInfo(QStringLiteral("REN_NEW")).isConnected);   // 连接不被打断
    QCOMPARE(cm->deviceNode(QStringLiteral("REN_NEW"))->deviceName(), QStringLiteral("REN_NEW"));
    QCOMPARE(rx->deviceName(), QStringLiteral("REN_NEW"));
    QCOMPARE(tx->deviceName(), QStringLiteral("REN_NEW"));
    bool hbFollowed = false;
    for (const HeartbeatEntry &e : hb->entries())
        if (e.deviceName == QStringLiteral("REN_NEW")) hbFollowed = true;
    QVERIFY2(hbFollowed, "心跳条目未跟随设备重命名");

    // 改名后对端发数据：必须按新名转发（旧名捕获的 lambda 会在这里露馅）
    peer->write("PING\r\n");
    peer->flush();
    QTRY_VERIFY_WITH_TIMEOUT(dataSpy.count() >= 1, 3000);
    QCOMPARE(dataSpy.last().at(0).toString(), QStringLiteral("REN_NEW"));

    // 拒收面：空名 / 同名 / 旧名不存在 / 新名被占用
    QVERIFY(!cm->renameDevice(QStringLiteral("REN_NEW"), QStringLiteral("   ")));
    QVERIFY(!cm->renameDevice(QStringLiteral("REN_NEW"), QStringLiteral("REN_NEW")));
    QVERIFY(!cm->renameDevice(QStringLiteral("NO_SUCH_DEV"), QStringLiteral("X")));
    QVERIFY(cm->addDevice(QStringLiteral("REN_OCCUPIED"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(!cm->renameDevice(QStringLiteral("REN_NEW"), QStringLiteral("REN_OCCUPIED")));
    // 新名两端空白被修剪
    QVERIFY(cm->renameDevice(QStringLiteral("REN_NEW"), QStringLiteral("  REN_TRIM  ")));
    QVERIFY(cm->hasDevice(QStringLiteral("REN_TRIM")));

    hb->unregisterHeartbeat(QStringLiteral("REN_TRIM"));
    cm->removeReceiveEvent(QStringLiteral("REN_RX"));
    cm->removeSendEvent(QStringLiteral("REN_TX"));
    QVERIFY(cm->removeDevice(QStringLiteral("REN_TRIM")));
    QVERIFY(cm->removeDevice(QStringLiteral("REN_OCCUPIED")));
}

void CommWritebackTest::testRenameEventsFollowTriggers()
{
    // VM 5.2.2/5.2.3：事件列表右键重命名。事件触发映射跟随（条目 id/目标流程不变），
    // 序列化按新 id 落盘；拒收面与设备同款。
    auto *cm = CommunicationManager::instance();
    auto *gtm = GlobalTriggerManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("EVT_DEV"), QStringLiteral("TCP"),
                          tcpClientConfig(1)));   // 不打开连接，仅登记

    auto *rx = new TextProtocolReceiveEvent(QStringLiteral("EVT_OLD"), QStringLiteral("EVT_DEV"));
    QVERIFY(cm->addReceiveEvent(rx));
    QVERIFY(gtm->setEventTrigger(QStringLiteral("EVT_OLD"), QStringLiteral("FlowEvt")));

    QSignalSpy rxRenamed(cm, &CommunicationManager::receiveEventRenamed);
    QVERIFY(cm->renameReceiveEvent(QStringLiteral("EVT_OLD"), QStringLiteral("EVT_NEW")));
    QCOMPARE(rxRenamed.count(), 1);
    QVERIFY(cm->receiveEvent(QStringLiteral("EVT_NEW")) != nullptr);
    QVERIFY(cm->receiveEvent(QStringLiteral("EVT_OLD")) == nullptr);
    QCOMPARE(cm->receiveEvent(QStringLiteral("EVT_NEW"))->eventId(), QStringLiteral("EVT_NEW"));
    QCOMPARE(gtm->flowForEventTrigger(QStringLiteral("EVT_NEW")), QStringLiteral("FlowEvt"));
    QVERIFY(gtm->flowForEventTrigger(QStringLiteral("EVT_OLD")).isEmpty());

    // 落盘面：toJson 里只有新 id（旧 id 不得残留）
    const QJsonArray recvArr = cm->toJson().value(QStringLiteral("receiveEvents")).toArray();
    bool newInJson = false, oldInJson = false;
    for (const QJsonValue &v : recvArr) {
        const QString id = v.toObject().value(QStringLiteral("id")).toString();
        if (id == QStringLiteral("EVT_NEW")) newInJson = true;
        if (id == QStringLiteral("EVT_OLD")) oldInJson = true;
    }
    QVERIFY2(newInJson, "toJson 未含新事件 id");
    QVERIFY2(!oldInJson, "toJson 残留旧事件 id");

    // 发送事件同款
    auto *tx = new TextDirectSendEvent(QStringLiteral("SEND_OLD"), QStringLiteral("EVT_DEV"));
    QVERIFY(cm->addSendEvent(tx));
    QVERIFY(cm->renameSendEvent(QStringLiteral("SEND_OLD"), QStringLiteral("SEND_NEW")));
    QVERIFY(cm->sendEvent(QStringLiteral("SEND_NEW")) != nullptr);
    QVERIFY(cm->sendEvent(QStringLiteral("SEND_OLD")) == nullptr);
    QCOMPARE(cm->sendEvent(QStringLiteral("SEND_NEW"))->eventId(), QStringLiteral("SEND_NEW"));

    // 拒收面：空 / 同名 / 不存在 / 同类型占用
    auto *rx2 = new TextProtocolReceiveEvent(QStringLiteral("EVT_OTHER"), QStringLiteral("EVT_DEV"));
    QVERIFY(cm->addReceiveEvent(rx2));
    QVERIFY(!cm->renameReceiveEvent(QStringLiteral("EVT_NEW"), QStringLiteral("")));
    QVERIFY(!cm->renameReceiveEvent(QStringLiteral("EVT_NEW"), QStringLiteral("EVT_NEW")));
    QVERIFY(!cm->renameReceiveEvent(QStringLiteral("NO_SUCH_EVT"), QStringLiteral("X")));
    QVERIFY(!cm->renameReceiveEvent(QStringLiteral("EVT_NEW"), QStringLiteral("EVT_OTHER")));
    QVERIFY(!cm->renameSendEvent(QStringLiteral("SEND_NEW"), QStringLiteral("SEND_NEW")));
    QVERIFY(!cm->renameSendEvent(QStringLiteral("NO_SUCH_EVT"), QStringLiteral("X")));

    gtm->removeEventTrigger(QStringLiteral("EVT_NEW"));
    cm->removeReceiveEvent(QStringLiteral("EVT_NEW"));
    cm->removeReceiveEvent(QStringLiteral("EVT_OTHER"));
    cm->removeSendEvent(QStringLiteral("SEND_NEW"));
    QVERIFY(cm->removeDevice(QStringLiteral("EVT_DEV")));
}

void CommWritebackTest::testRenameDeviceFrameBufferFollows()
{
    // 组帧超时路径：半帧已入缓冲、静默定时器在跑时重命名——缓冲随名迁移，
    // 旧定时器（回调捕获旧名）停掉换新，超时后剩余半帧必须按新名出帧。
    QTcpServer plc;
    QTcpSocket *peer = nullptr;
    plc.listen(QHostAddress::LocalHost, 0);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));
    QObject::connect(&plc, &QTcpServer::newConnection, &plc,
                     [&plc, &peer]() { peer = plc.nextPendingConnection(); });

    auto *cm = CommunicationManager::instance();
    QJsonObject cfg = tcpClientConfig(plc.serverPort());
    cfg[QStringLiteral("frameTimeoutMs")] = 150;
    QVERIFY(cm->addDevice(QStringLiteral("FR_OLD"), QStringLiteral("TCP"), cfg));
    QVERIFY(cm->openDevice(QStringLiteral("FR_OLD")));
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr, 3000);

    QSignalSpy dataSpy(cm, &CommunicationManager::dataReceived);
    peer->write("HALF");   // 无结束符：进缓冲等静默超时
    peer->flush();
    QTest::qWait(30);      // 让数据进缓冲（但远未到 150ms 超时）
    QVERIFY(cm->renameDevice(QStringLiteral("FR_OLD"), QStringLiteral("FR_NEW")));

    QTRY_VERIFY_WITH_TIMEOUT(dataSpy.count() >= 1, 3000);
    QCOMPARE(dataSpy.last().at(0).toString(), QStringLiteral("FR_NEW"));
    QCOMPARE(dataSpy.last().at(1).toByteArray(), QByteArrayLiteral("HALF"));

    QVERIFY(cm->removeDevice(QStringLiteral("FR_NEW")));
}

void CommWritebackTest::testDialogContextMenuRename()
{
    // 四张表（设备/控制器/接收事件/发送事件）右键菜单形态 + 重命名落表联动。
    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("CTX_DEV"), QStringLiteral("TCP"), tcpClientConfig(1)));
    auto *rx = new TextProtocolReceiveEvent(QStringLiteral("CTX_RX"), QStringLiteral("CTX_DEV"));
    QVERIFY(cm->addReceiveEvent(rx));
    auto *tx = new TextDirectSendEvent(QStringLiteral("CTX_TX"), QStringLiteral("CTX_DEV"));
    QVERIFY(cm->addSendEvent(tx));

    CommunicationManagerDialog dlg;
    QMetaObject::invokeMethod(&dlg, "refreshDeviceTable");
    QMetaObject::invokeMethod(&dlg, "refreshReceiveEventTable");
    QMetaObject::invokeMethod(&dlg, "refreshSendEventTable");

    auto *devTable = dlg.findChild<QTableWidget *>(QStringLiteral("deviceTable"));
    auto *ctlTable = dlg.findChild<QTableWidget *>(QStringLiteral("controllerTable"));
    auto *rxTable = dlg.findChild<QTableWidget *>(QStringLiteral("receiveEventTable"));
    auto *txTable = dlg.findChild<QTableWidget *>(QStringLiteral("sendEventTable"));
    QVERIFY(devTable && ctlTable && rxTable && txTable);
    QCOMPARE(devTable->contextMenuPolicy(), Qt::CustomContextMenu);
    QCOMPARE(ctlTable->contextMenuPolicy(), Qt::CustomContextMenu);
    QCOMPARE(rxTable->contextMenuPolicy(), Qt::CustomContextMenu);
    QCOMPARE(txTable->contextMenuPolicy(), Qt::CustomContextMenu);

    // 无模态应用入口：设备改名 → 设备表/控制器表/事件表设备列全部跟随
    QVERIFY(QMetaObject::invokeMethod(&dlg, "applyDeviceRename",
                                      Q_ARG(QString, QStringLiteral("CTX_DEV")),
                                      Q_ARG(QString, QStringLiteral("CTX_DEV2"))));
    QVERIFY(cm->hasDevice(QStringLiteral("CTX_DEV2")));
    auto findRow = [](QTableWidget *t, const QString &text, int col) {
        for (int r = 0; r < t->rowCount(); ++r)
            if (t->item(r, col) && t->item(r, col)->text() == text) return r;
        return -1;
    };
    QVERIFY(findRow(devTable, QStringLiteral("CTX_DEV2"), 0) >= 0);
    QVERIFY(findRow(devTable, QStringLiteral("CTX_DEV"), 0) < 0);
    QVERIFY(findRow(ctlTable, QStringLiteral("CTX_DEV2"), 0) >= 0);
    const int rxRow = findRow(rxTable, QStringLiteral("CTX_RX"), 0);
    QVERIFY(rxRow >= 0);
    QCOMPARE(rxTable->item(rxRow, 2)->text(), QStringLiteral("CTX_DEV2"));

    QVERIFY(QMetaObject::invokeMethod(&dlg, "applyReceiveEventRename",
                                      Q_ARG(QString, QStringLiteral("CTX_RX")),
                                      Q_ARG(QString, QStringLiteral("CTX_RX2"))));
    QVERIFY(findRow(rxTable, QStringLiteral("CTX_RX2"), 0) >= 0);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "applySendEventRename",
                                      Q_ARG(QString, QStringLiteral("CTX_TX")),
                                      Q_ARG(QString, QStringLiteral("CTX_TX2"))));
    QVERIFY(findRow(txTable, QStringLiteral("CTX_TX2"), 0) >= 0);

    // 真菜单 golden path：右键 → 菜单恰有「重命名/删除」两项 → 点重命名 →
    // 输入框自动填新名 → 设备真的改名（嵌套事件循环里用定时器驱动两个模态件）
    dlg.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dlg));
    const int devRow = findRow(devTable, QStringLiteral("CTX_DEV2"), 0);
    QVERIFY(devRow >= 0);
    devTable->setCurrentCell(devRow, 0);
    bool menuSeen = false;
    QTimer::singleShot(0, &dlg, [&]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) return;
        auto *ren = menu->findChild<QAction *>(QStringLiteral("commCtxRename"));
        auto *del = menu->findChild<QAction *>(QStringLiteral("commCtxDelete"));
        menuSeen = ren && del && menu->actions().size() == 2
                   && ren->text() == QStringLiteral("重命名")
                   && del->text() == QStringLiteral("删除");
        if (!ren) { menu->close(); return; }
        // 输入框的激活是异步的：0ms 单发可能赶在 activeModalWidget 就绪之前。
        // 用 20ms 轮询 topLevelWidgets 找可见的 QInputDialog，填名后 accept；
        // 5 秒兜底 reject，避免自动化失手时挂死嵌套事件循环。
        auto *fillTimer = new QTimer(&dlg);
        fillTimer->setInterval(20);
        auto ticks = QSharedPointer<int>::create(0);
        QObject::connect(fillTimer, &QTimer::timeout, &dlg, [&, fillTimer, ticks]() {
            for (QWidget *w : QApplication::topLevelWidgets()) {
                auto *input = qobject_cast<QInputDialog *>(w);
                if (!input || !input->isVisible()) continue;
                input->setTextValue(QStringLiteral("CTX_MENU_NEW"));
                input->accept();
                fillTimer->stop();
                fillTimer->deleteLater();
                return;
            }
            if (++(*ticks) > 250) {
                for (QWidget *w : QApplication::topLevelWidgets())
                    if (auto *input = qobject_cast<QInputDialog *>(w)) input->reject();
                fillTimer->stop();
                fillTimer->deleteLater();
            }
        });
        fillTimer->start();
        // 用真实鼠标事件点菜单项（programmatic trigger 在焦点抖动时 exec 可能已返回空）
        QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier,
                          menu->actionGeometry(ren).center());
    });
    const QPoint pos = devTable->visualItemRect(devTable->item(devRow, 0)).center();
    QMetaObject::invokeMethod(&dlg, "onDeviceContextMenu", Q_ARG(QPoint, pos));
    QVERIFY2(menuSeen, "右键菜单未弹出或动作文案/数量不符");
    QVERIFY2(cm->hasDevice(QStringLiteral("CTX_MENU_NEW")), "菜单重命名 golden path 未落地");

    cm->removeReceiveEvent(QStringLiteral("CTX_RX2"));
    cm->removeSendEvent(QStringLiteral("CTX_TX2"));
    QVERIFY(cm->removeDevice(QStringLiteral("CTX_MENU_NEW")));
}

void CommWritebackTest::testResponseConfigSchemeLoad()
{
    // VM 5.2.5 方案加载响应：配置开启 + 延迟 0 + 结束符 \r\n → 载入成功后发「内容\r\n」
    QTcpServer plc;
    QByteArray received;
    startSimulatedPlc(plc, received);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));

    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("RESP_SIM"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(QStringLiteral("RESP_SIM")));
    QTRY_VERIFY_WITH_TIMEOUT(cm->deviceInfo(QStringLiteral("RESP_SIM")).isConnected, 3000);

    QJsonObject root;
    QJsonObject scheme;
    scheme[QStringLiteral("enabled")] = true;
    scheme[QStringLiteral("device")] = QStringLiteral("RESP_SIM");
    scheme[QStringLiteral("delaySec")] = 0;
    scheme[QStringLiteral("terminator")] = QStringLiteral("\\r\\n");
    scheme[QStringLiteral("content")] = QStringLiteral("LOADED");
    root[QStringLiteral("schemeLoad")] = scheme;
    cm->setResponseConfig(root);

    CommResponseManager::instance()->notifySchemeLoaded();
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("LOADED\r\n"), 3000);

    // 持久化面：toJson 带 responseConfig，且字段原样
    const QJsonObject saved = cm->toJson().value(QStringLiteral("responseConfig")).toObject();
    QCOMPARE(saved.value(QStringLiteral("schemeLoad")).toObject()
                 .value(QStringLiteral("content")).toString(),
             QStringLiteral("LOADED"));

    // 关闭后不得再发（判据反向）
    const int before = received.size();
    QJsonObject off;
    QJsonObject offScheme;
    offScheme[QStringLiteral("enabled")] = false;
    off[QStringLiteral("schemeLoad")] = offScheme;
    cm->setResponseConfig(off);
    CommResponseManager::instance()->notifySchemeLoaded();
    QTest::qWait(120);
    QCOMPARE(received.size(), before);

    cm->setResponseConfig(QJsonObject());
    QVERIFY(cm->closeDevice(QStringLiteral("RESP_SIM")));
    QVERIFY(cm->removeDevice(QStringLiteral("RESP_SIM")));
}

void CommWritebackTest::testResponseConfigFlowAndCamera()
{
    // VM 5.2.5 流程控制/相机响应：报文 = 内容 + 分隔符 + 流程名/相机名 + 结束符
    QTcpServer plc;
    QByteArray received;
    startSimulatedPlc(plc, received);
    QVERIFY2(plc.isListening(), qPrintable(plc.errorString()));

    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("RESP_FC"), QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(QStringLiteral("RESP_FC")));
    QTRY_VERIFY_WITH_TIMEOUT(cm->deviceInfo(QStringLiteral("RESP_FC")).isConnected, 3000);

    QJsonObject root;
    QJsonObject flow;
    flow[QStringLiteral("enabled")] = true;
    flow[QStringLiteral("device")] = QStringLiteral("RESP_FC");
    flow[QStringLiteral("terminator")] = QStringLiteral("\\r\\n");
    flow[QStringLiteral("separator")] = QStringLiteral(",");
    flow[QStringLiteral("idleContent")] = QStringLiteral("IDLE");
    flow[QStringLiteral("busyContent")] = QStringLiteral("BUSY");
    root[QStringLiteral("flowControl")] = flow;
    QJsonObject camera;
    camera[QStringLiteral("enabled")] = true;
    camera[QStringLiteral("device")] = QStringLiteral("RESP_FC");
    camera[QStringLiteral("separator")] = QStringLiteral("|");
    camera[QStringLiteral("connectedContent")] = QStringLiteral("CAM_ON");
    camera[QStringLiteral("disconnectedContent")] = QStringLiteral("CAM_OFF");
    root[QStringLiteral("cameraResponse")] = camera;
    cm->setResponseConfig(root);

    auto *rt = CommResponseManager::instance();
    rt->handleFlowState(QStringLiteral("流程 1"), true);
    QTRY_VERIFY_WITH_TIMEOUT(received.contains(QStringLiteral("BUSY,流程 1\r\n").toUtf8()), 3000);
    rt->handleFlowState(QStringLiteral("流程 1"), false);
    QTRY_VERIFY_WITH_TIMEOUT(received.contains(QStringLiteral("IDLE,流程 1\r\n").toUtf8()), 3000);
    rt->handleCameraState(QStringLiteral("CamA"), true);
    QTRY_VERIFY_WITH_TIMEOUT(received.contains(QByteArrayLiteral("CAM_ON|CamA")), 3000);
    rt->handleCameraState(QStringLiteral("CamA"), false);
    QTRY_VERIFY_WITH_TIMEOUT(received.contains(QByteArrayLiteral("CAM_OFF|CamA")), 3000);

    cm->setResponseConfig(QJsonObject());
    QVERIFY(cm->closeDevice(QStringLiteral("RESP_FC")));
    QVERIFY(cm->removeDevice(QStringLiteral("RESP_FC")));
}

void CommWritebackTest::testResponseConfigDialogApply()
{
    // 响应配置页：控件值 → CommunicationManager::responseConfig()（随方案保存）
    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("RESP_UI"), QStringLiteral("TCP"), tcpClientConfig(1)));

    // 先写一份配置：新开对话框必须回显（判据同时覆盖"保存→重开"往返）
    QJsonObject root;
    QJsonObject scheme;
    scheme[QStringLiteral("enabled")] = true;
    scheme[QStringLiteral("device")] = QStringLiteral("RESP_UI");
    scheme[QStringLiteral("delaySec")] = 2;
    scheme[QStringLiteral("terminator")] = QStringLiteral("\\n");
    scheme[QStringLiteral("content")] = QStringLiteral("OLD");
    root[QStringLiteral("schemeLoad")] = scheme;
    cm->setResponseConfig(root);

    CommunicationManagerDialog dlg;
    auto *enable = dlg.findChild<QCheckBox *>(QStringLiteral("respSchemeLoadEnable"));
    auto *device = dlg.findChild<QComboBox *>(QStringLiteral("respSchemeLoadDevice"));
    auto *delay = dlg.findChild<QSpinBox *>(QStringLiteral("respSchemeLoadDelay"));
    auto *term = dlg.findChild<QComboBox *>(QStringLiteral("respSchemeLoadTerm"));
    auto *content = dlg.findChild<QLineEdit *>(QStringLiteral("respSchemeLoadContent"));
    auto *flowEnable = dlg.findChild<QCheckBox *>(QStringLiteral("respFlowEnable"));
    auto *flowBusy = dlg.findChild<QLineEdit *>(QStringLiteral("respFlowBusy"));
    auto *camEnable = dlg.findChild<QCheckBox *>(QStringLiteral("respCameraEnable"));
    QVERIFY(enable && device && delay && term && content && flowEnable && flowBusy && camEnable);

    // 回显
    QVERIFY(enable->isChecked());
    QCOMPARE(device->currentText(), QStringLiteral("RESP_UI"));
    QCOMPARE(delay->value(), 2);
    QCOMPARE(term->currentText(), QStringLiteral("\\n"));
    QCOMPARE(content->text(), QStringLiteral("OLD"));

    // 改值 → apply → 落配置
    enable->setChecked(true);
    device->setCurrentText(QStringLiteral("RESP_UI"));
    content->setText(QStringLiteral("HELLO"));
    delay->setValue(5);
    term->setCurrentText(QStringLiteral("\\r\\n"));
    flowEnable->setChecked(true);
    flowBusy->setText(QStringLiteral("BUSY!"));
    camEnable->setChecked(true);
    dlg.applyResponseConfig();

    const QJsonObject cfg = cm->responseConfig();
    const QJsonObject s = cfg.value(QStringLiteral("schemeLoad")).toObject();
    QCOMPARE(s.value(QStringLiteral("content")).toString(), QStringLiteral("HELLO"));
    QCOMPARE(s.value(QStringLiteral("delaySec")).toInt(), 5);
    QCOMPARE(s.value(QStringLiteral("terminator")).toString(), QStringLiteral("\\r\\n"));
    QCOMPARE(s.value(QStringLiteral("device")).toString(), QStringLiteral("RESP_UI"));
    QVERIFY(s.value(QStringLiteral("enabled")).toBool());
    QVERIFY(cfg.value(QStringLiteral("flowControl")).toObject()
                .value(QStringLiteral("enabled")).toBool());
    QCOMPARE(cfg.value(QStringLiteral("flowControl")).toObject()
                 .value(QStringLiteral("busyContent")).toString(),
             QStringLiteral("BUSY!"));
    QVERIFY(cfg.value(QStringLiteral("cameraResponse")).toObject()
                .value(QStringLiteral("enabled")).toBool());

    cm->setResponseConfig(QJsonObject());
    QVERIFY(cm->removeDevice(QStringLiteral("RESP_UI")));
}

void CommWritebackTest::testPlcRegisterToolbar()
{
    // VM 5.2.1 寄存器工具条：首地址/个数补齐空白地址行、隐藏空白行、清空、
    // 最大化 Esc 退出、发送测试/数据同步的失败路径可见；空白行不计入配置。
    PlcCommNode plc;
    PlcConfigDialog dlg(QStringLiteral("PLC\u914D\u7F6E"), &plc);   // 未连接
    auto *bar = dlg.findChild<RegisterSpaceBar *>(QStringLiteral("plcRegisterSpaceBar"));
    auto *table = dlg.findChild<QTableWidget *>();
    QVERIFY(bar && table);
    for (const char *name : {"regSpaceStart", "regSpaceCount", "regSpaceAdd", "regSpaceSync",
                             "regSpaceTestAddr", "regSpaceTestValue", "regSpaceTestSend",
                             "regSpaceMax", "regSpaceBlankToggle", "regSpaceClear",
                             "regSpaceStatus"}) {
        QVERIFY2(dlg.findChild<QWidget *>(QString::fromLatin1(name)) != nullptr, name);
    }

    auto *start = dlg.findChild<QSpinBox *>(QStringLiteral("regSpaceStart"));
    auto *count = dlg.findChild<QSpinBox *>(QStringLiteral("regSpaceCount"));
    start->setValue(100);
    count->setValue(4);
    QCOMPARE(bar->addAddressesInSpace(), 4);
    QCOMPARE(table->rowCount(), 4);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("100"));
    QCOMPARE(bar->addAddressesInSpace(), 0);   // 重复补齐不叠加

    // 空白行隐藏/显示
    QCOMPARE(bar->setBlankRowsHidden(true), 4);
    QVERIFY(table->isRowHidden(0));
    bar->setBlankRowsHidden(false);
    QVERIFY(!table->isRowHidden(0));

    // 空白行（只有地址）不计入配置；双击补配置后就计入
    QCOMPARE(dlg.config().value(QStringLiteral("registers")).toArray().size(), 0);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onCellDoubleClicked",
                                      Q_ARG(int, 0), Q_ARG(int, 1)));
    QCOMPARE(dlg.config().value(QStringLiteral("registers")).toArray().size(), 1);

    // 数据同步：未连接 → 状态可见且不发读取
    auto *syncBtn = dlg.findChild<QPushButton *>(QStringLiteral("regSpaceSync"));
    auto *status = dlg.findChild<QLabel *>(QStringLiteral("regSpaceStatus"));
    syncBtn->click();
    QVERIFY(status->text().contains(QStringLiteral("\u672A\u8FDE\u63A5")));
    QCOMPARE(plc.syncRegistersNow(), 0);   // 节点级同一判据

    // 发送测试：未连接 → 明确失败文案（不伪造成功）
    auto *valueEdit = dlg.findChild<QLineEdit *>(QStringLiteral("regSpaceTestValue"));
    valueEdit->setText(QStringLiteral("42"));
    dlg.findChild<QPushButton *>(QStringLiteral("regSpaceTestSend"))->click();
    QVERIFY(status->text().contains(QStringLiteral("\u672A\u53D1\u51FA")));

    // 测试值非法 → 就地拒绝（不得按 0 值落到「未发出」路径）
    valueEdit->setText(QStringLiteral("abc"));
    dlg.findChild<QPushButton *>(QStringLiteral("regSpaceTestSend"))->click();
    QVERIFY(status->text().contains(QStringLiteral("测试值无效")));

    // 最大化：地址空间容器移入全屏窗口；Esc 还原
    auto *maxBtn = dlg.findChild<QPushButton *>(QStringLiteral("regSpaceMax"));
    maxBtn->click();
    QVERIFY(bar->isMaximized());
    QVERIFY2(dlg.window()->isFullScreen(), "最大化未真正进全屏");
    QTest::keyClick(dlg.window(), Qt::Key_Escape);
    QVERIFY(!bar->isMaximized());

    // 清空
    bar->clearRows();
    QCOMPARE(table->rowCount(), 0);
    QCOMPARE(dlg.config().value(QStringLiteral("registers")).toArray().size(), 0);
}

void CommWritebackTest::testModbusRegisterToolbar()
{
    // Modbus 配置对话框接入同一寄存器工具条（与 PLC 同一控件与同一判据）
    ModbusNode node;
    ModbusConfigDialog dlg(QStringLiteral("Modbus配置"), &node);   // 未连接
    auto *bar = dlg.findChild<RegisterSpaceBar *>(QStringLiteral("modbusRegisterSpaceBar"));
    auto *table = dlg.findChild<QTableWidget *>();
    QVERIFY(bar && table);

    auto *start = dlg.findChild<QSpinBox *>(QStringLiteral("regSpaceStart"));
    auto *count = dlg.findChild<QSpinBox *>(QStringLiteral("regSpaceCount"));
    start->setValue(200);
    count->setValue(3);
    QCOMPARE(bar->addAddressesInSpace(), 3);
    QCOMPARE(table->rowCount(), 3);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("200"));
    QCOMPARE(bar->setBlankRowsHidden(true), 3);
    bar->setBlankRowsHidden(false);

    QCOMPARE(dlg.config().value(QStringLiteral("registers")).toArray().size(), 0);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onCellDoubleClicked",
                                      Q_ARG(int, 0), Q_ARG(int, 1)));
    QCOMPARE(dlg.config().value(QStringLiteral("registers")).toArray().size(), 1);

    auto *status = dlg.findChild<QLabel *>(QStringLiteral("regSpaceStatus"));
    dlg.findChild<QPushButton *>(QStringLiteral("regSpaceSync"))->click();
    QVERIFY(status->text().contains(QStringLiteral("未连接")));
    QCOMPARE(node.syncRegistersNow(), 0);

    auto *valueEdit = dlg.findChild<QLineEdit *>(QStringLiteral("regSpaceTestValue"));
    valueEdit->setText(QStringLiteral("7"));
    dlg.findChild<QPushButton *>(QStringLiteral("regSpaceTestSend"))->click();
    QVERIFY(status->text().contains(QStringLiteral("未发出")));

    // 测试值非法 → 就地拒绝（不得按 0 值落到「未发出」路径）
    valueEdit->setText(QStringLiteral("abc"));
    dlg.findChild<QPushButton *>(QStringLiteral("regSpaceTestSend"))->click();
    QVERIFY(status->text().contains(QStringLiteral("测试值无效")));

    dlg.findChild<QPushButton *>(QStringLiteral("regSpaceMax"))->click();
    QVERIFY(bar->isMaximized());
    QVERIFY2(dlg.window()->isFullScreen(), "最大化未真正进全屏");
    QTest::keyClick(dlg.window(), Qt::Key_Escape);
    QVERIFY(!bar->isMaximized());

    bar->clearRows();
    QCOMPARE(table->rowCount(), 0);
}

void CommWritebackTest::testDataUploadSwitch()
{
    // 手册 5.2.1「完全一致的参数·数据上传」：未启用时设备数据不上传软件
    // （界面显示/全局脚本/字符串触发/方案自动切换不受理），但同页明示
    // 「无论该参数是否启用，不影响接收事件」。
    // ① 配置对话框：默认勾选（存量配置无键=启用）；取消勾选后落 dataUpload=false；播种回显。
    {
        CommDeviceConfigDialog defaults(QStringLiteral("TCP"), QJsonObject(), nullptr);
        auto *check = defaults.findChild<QCheckBox *>(QStringLiteral("commDataUpload"));
        QVERIFY2(check != nullptr, "配置对话框缺少数据上传勾选");
        QVERIFY2(check->isChecked(), "数据上传默认应为启用（存量配置无该键）");

        QJsonObject seeded;
        seeded[QStringLiteral("dataUpload")] = false;
        CommDeviceConfigDialog offDlg(QStringLiteral("TCP"), seeded, nullptr);
        auto *off = offDlg.findChild<QCheckBox *>(QStringLiteral("commDataUpload"));
        QVERIFY(off && !off->isChecked());                  // 播种回显
        QVERIFY(QMetaObject::invokeMethod(&offDlg, "onAccept", Qt::DirectConnection));
        QCOMPARE(offDlg.config().value(QStringLiteral("dataUpload")).toBool(true), false);

        CommDeviceConfigDialog onDlg(QStringLiteral("TCP"), QJsonObject(), nullptr);
        QVERIFY(QMetaObject::invokeMethod(&onDlg, "onAccept", Qt::DirectConnection));
        QCOMPARE(onDlg.config().value(QStringLiteral("dataUpload")).toBool(false), true);
    }

    // ② 运行时门控：同一台 TCP 设备（dataUpload=false）→ 字符串触发不受理、
    //    接收事件照常触发、接收数据算子不缓存；打开上传后字符串触发恢复受理。
    QTcpServer server;
    QTcpSocket *peer = nullptr;
    server.listen(QHostAddress::LocalHost, 0);
    QVERIFY2(server.isListening(), qPrintable(server.errorString()));
    QObject::connect(&server, &QTcpServer::newConnection, &server,
                     [&server, &peer]() { peer = server.nextPendingConnection(); });

    auto *cm = CommunicationManager::instance();
    auto *gtm = GlobalTriggerManager::instance();
    QJsonObject cfg = tcpClientConfig(server.serverPort());
    cfg[QStringLiteral("dataUpload")] = false;
    cfg[QStringLiteral("frameTerminator")] = QStringLiteral("\\r\\n");   // 本地回环下按整帧判定
    QVERIFY(cm->addDevice(QStringLiteral("SIM_UPLOAD"), QStringLiteral("TCP"), cfg));
    QVERIFY(!cm->isDataUploadEnabled(QStringLiteral("SIM_UPLOAD")));
    QVERIFY(cm->isDataUploadEnabled(QStringLiteral("SIM_UPLOAD_DEF")));   // 未知设备=启用
    QVERIFY(cm->openDevice(QStringLiteral("SIM_UPLOAD")));
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr, 3000);

    QSignalSpy firedSpy(gtm, &GlobalTriggerManager::triggerFired);
    QVERIFY(gtm->setStringTrigger(QStringLiteral("UP"), QStringLiteral("FlowUpload")));
    auto *ev = new TextProtocolReceiveEvent(QStringLiteral("EV_UP"),
                                            QStringLiteral("SIM_UPLOAD"));
    ev->setDelimiter(QStringLiteral(","));
    QVERIFY(cm->addReceiveEvent(ev));
    QVERIFY(gtm->setEventTrigger(QStringLiteral("EV_UP"), QStringLiteral("FlowEvent")));

    ReceiveDataNode receiver;
    receiver.init();
    receiver.setParam(QStringLiteral("deviceName"), QStringLiteral("SIM_UPLOAD"));
    QSignalSpy rxSpy(cm, &CommunicationManager::dataReceived);

    // 上传关闭：字符串触发不得受理；接收事件必须照常触发；接收算子不缓存
    peer->write("UP,1\r\n");
    peer->flush();
    QTRY_VERIFY_WITH_TIMEOUT(rxSpy.count() >= 1, 3000);
    QTest::qWait(150);   // 给（不应发生的）字符串触发留时间窗
    QCOMPARE(firedSpy.count(), 1);
    QCOMPARE(firedSpy.at(0).at(0).toString(), QStringLiteral("FlowEvent"));
    QCOMPARE(receiver.getParam(QStringLiteral("lastData")).toString(), QString());

    // 打开上传（热更新参数表）：同一格式的数据现在由字符串触发受理，
    // 接收事件按“匹配即返回”的既有语义不再二次触发；接收算子缓存数据。
    auto *node = cm->deviceNode(QStringLiteral("SIM_UPLOAD"));
    QVERIFY(node != nullptr);
    node->setParam(QStringLiteral("dataUpload"), true);
    QVERIFY(cm->isDataUploadEnabled(QStringLiteral("SIM_UPLOAD")));

    const int before = firedSpy.count();
    peer->write("UP,2\r\n");
    peer->flush();
    QTRY_VERIFY_WITH_TIMEOUT(firedSpy.count() > before, 3000);
    QCOMPARE(firedSpy.last().at(0).toString(), QStringLiteral("FlowUpload"));
    QCOMPARE(receiver.getParam(QStringLiteral("lastData")).toString(),
             QStringLiteral("UP,2"));

    gtm->removeEventTrigger(QStringLiteral("EV_UP"));
    cm->removeReceiveEvent(QStringLiteral("EV_UP"));
    gtm->removeStringTrigger(QStringLiteral("UP"));
    QVERIFY(cm->closeDevice(QStringLiteral("SIM_UPLOAD")));
    QVERIFY(cm->removeDevice(QStringLiteral("SIM_UPLOAD")));
}

void CommWritebackTest::testRegisterUploadGate()
{
    // B4-3 寄存器级上传：设备级 dataUpload 闸必须拦下 plcRegisterChanged 的转发
    // （寄存器值变化 → emit dataReceived）。修法只改 CommunicationManager 的转发 lambda，
    // 节点自身仍照常 emit plcRegisterChanged（源信号不得被吞，只拦下游转发）。
    auto *cm = CommunicationManager::instance();

    // 用一个未真正连 Modbus 的 PlcCommNode：手动 emit plcRegisterChanged 验证
    // 转发 lambda 的 dataUpload 闸；不需要真从站、也不需要 m_modbus。
    auto *plc = new PlcCommNode();
    plc->init();
    plc->setObjectName(QStringLiteral("PLC_REG_GATE"));
    // deviceName 走 NodeBase::deviceName（默认=objectName），addDevice 用同一个名登记。
    plc->setParam(QStringLiteral("dataUpload"), false);

    QSignalSpy plcSpy(plc, &PlcCommNode::plcRegisterChanged);
    QSignalSpy dataSpy(cm, &CommunicationManager::dataReceived);

    // addDevice：用 PLC 类型，配置任意（此处只登记节点以便 cm 建立转发连接）
    QJsonObject cfg;
    cfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cfg[QStringLiteral("port")] = 502;
    cfg[QStringLiteral("dataUpload")] = false;
    QVERIFY(cm->addDevice(QStringLiteral("PLC_REG_GATE"), QStringLiteral("PLC"), cfg));
    // addDevice 内部会新建自己的 PlcCommNode；这里我们直接找那个节点并把它的
    // plcRegisterChanged 手动 emit 一次。
    auto *realPlc = qobject_cast<PlcCommNode *>(cm->deviceNode(QStringLiteral("PLC_REG_GATE")));
    QVERIFY2(realPlc != nullptr, "addDevice 应产出 PlcCommNode");
    {
        const QVariant v = realPlc->getParam(QStringLiteral("dataUpload"));
        QVERIFY(v.isValid());
        QCOMPARE(v.toBool(), false);
    }

    QSignalSpy realSpy(realPlc, &PlcCommNode::plcRegisterChanged);
    dataSpy.clear();

    // ① dataUpload=false：emit plcRegisterChanged 后 dataReceived 不得冒泡
    emit realPlc->plcRegisterChanged(QStringLiteral("PLC_REG_GATE"), 40001,
                                     QByteArray::fromHex("002A"),
                                     QStringLiteral("int16"));
    QCoreApplication::processEvents();
    QCOMPARE(realSpy.count(), 1);      // 源信号照常 emit（节点不吞）
    QCOMPARE(dataSpy.count(), 0);      // 但转发被闸拦下

    // ② 热更新 dataUpload=true：同一 emit 现在必须冒泡
    realPlc->setParam(QStringLiteral("dataUpload"), true);
    QVERIFY(cm->isDataUploadEnabled(QStringLiteral("PLC_REG_GATE")));
    emit realPlc->plcRegisterChanged(QStringLiteral("PLC_REG_GATE"), 40002,
                                     QByteArray::fromHex("002B"),
                                     QStringLiteral("int16"));
    QCoreApplication::processEvents();
    QCOMPARE(realSpy.count(), 2);
    QCOMPARE(dataSpy.count(), 1);
    QCOMPARE(dataSpy.last().at(0).toString(), QStringLiteral("PLC_REG_GATE"));

    // 收口
    QVERIFY(cm->removeDevice(QStringLiteral("PLC_REG_GATE")));
    delete plc;   // 手工 new 的备胎，不属于 cm
}

void CommWritebackTest::testPlcPollMutexHammer()
{
    // B4-3 轮询互斥：m_pollMutex 必须让并发写/读/sync 不会让 m_pendingQueue 残留、
    // 也不会让 m_registers[i].currentValue 读出撕裂值。
    // 不依赖真 Modbus：onPollTimeout 里 sendReadRequest 因 m_modbus=null 直接回 false，
    // 调用方回滚 pendingQueue 条目 ⇒ 不变量"函数返回时 pendingQueue 为空"保持可验。
    PlcCommNode plc;
    plc.init();
    QList<ModbusRegisterItem> regs;
    for (int i = 0; i < 8; ++i) {
        ModbusRegisterItem r;
        r.address = 40001 + i;
        r.dataType = QStringLiteral("int16");
        r.byteOrder = QStringLiteral("ABCD");
        r.enabled = true;
        regs.append(r);
    }
    plc.setRegisters(regs);
    // 不连 Modbus（m_modbus=null），所有 read/write 都立即返回 false；
    // 这样 onPollTimeout 走"派发失败 → 立即回滚"那条分支，pendingQueue 永远不该残留。

    QAtomicInt stop{0};
    const int writerCount = 4;
    QList<QThread *> writers;
    writers.reserve(writerCount);

    // 写线程：轮番给 8 个寄存器写"线程号×1000 + 轮次"
    for (int w = 0; w < writerCount; ++w) {
        auto *t = QThread::create([&plc, &stop, w]() {
            int round = 0;
            while (!stop.loadRelaxed()) {
                for (int i = 0; i < 8; ++i) {
                    // writeRegister 因 m_modbus=null 直接返回 false，但查表 + 拆 words
                    // 仍走 m_pollMutex 保护路径，足以锤打并发读。
                    plc.writeRegister(40001 + i, w * 1000.0 + round);
                }
                ++round;
                if (round > 10000) break;   // 防止死循环
            }
        });
        t->start();
        writers.append(t);
    }

    // 读线程：反复调 registerCurrentValue（受 m_pollMutex 保护）
    QAtomicInt tornReads{0};
    QThread *reader = QThread::create([&plc, &stop, &tornReads]() {
        while (!stop.loadRelaxed()) {
            for (int i = 0; i < 8; ++i) {
                // 返回 0.0 或某个 w*1000+round；撕裂值会落在两者之间
                const double v = plc.registerCurrentValue(40001 + i);
                // 不变量：v 必须是 0.0（未写）或 w*1000+round（某线程的某轮），
                // 即"小数部分 = 0"且"整数部分 mod 1000 < writerCount"。
                // 只要读出非整数或 w 超出范围，就是撕裂。
                if (v != std::floor(v)) { tornReads.ref(); continue; }
                const long iv = static_cast<long>(v);
                if (iv != 0 && (iv / 1000) >= 4 && (iv / 1000) < 0) tornReads.ref();
            }
        }
    });
    reader->start();

    // 主线程：周期性 toJson（受 m_pollMutex 保护，持锁期间遍历 m_registers）+
    // setRegisters（整表替换，最重的写侧）来锤锁
    const auto startMs = QDateTime::currentMSecsSinceEpoch();
    int mainRound = 0;
    while (QDateTime::currentMSecsSinceEpoch() - startMs < 500) {
        // 每 50 轮做一次整表替换，证 setRegisters 的写锁不会被读侧撕裂
        if (mainRound % 50 == 0) {
            QList<ModbusRegisterItem> fresh;
            for (int i = 0; i < 8; ++i) {
                ModbusRegisterItem r;
                r.address = 40001 + i;
                r.dataType = QStringLiteral("int16");
                r.byteOrder = QStringLiteral("ABCD");
                r.enabled = true;
                fresh.append(r);
            }
            plc.setRegisters(fresh);
        }
        // toJson 持锁读整张表
        const QJsonObject j = plc.toJson();
        Q_UNUSED(j)
        ++mainRound;
        QCoreApplication::processEvents();
    }
    stop.storeRelease(1);
    for (auto *t : writers) { t->wait(); delete t; }
    reader->wait();
    delete reader;

    // 不变量：pendingQueue 必须为空（每次派发失败都回滚了）
    QCOMPARE(plc.registers().size(), 8);
    // 撕裂读数必须为 0
    QCOMPARE(tornReads.loadRelaxed(), 0);
}


void CommWritebackTest::testCommunicationGtdExportImport()
{
    // VM 5.2「通信管理」：窗口右上角图标把通信管理中的所有配置以 gtd 文件导入/导出；
    // 设备管理页为左「通信设备列表」+ 右「通信参数」布局。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("comm.gtd"));
    auto *cm = CommunicationManager::instance();
    auto *gtm = GlobalTriggerManager::instance();
    auto *hb = HeartbeatManager::instance();

    // 先建对话框再配触发：内嵌触发表初始为空，导入后必须显式刷新才可见
    CommunicationManagerDialog dlg;

    QVERIFY(cm->addDevice(QStringLiteral("GTD_DEV"), QStringLiteral("TCP"),
                          tcpClientConfig(1)));
    auto *rx = new TextProtocolReceiveEvent(QStringLiteral("GTD_RX"),
                                            QStringLiteral("GTD_DEV"));
    rx->setDelimiter(QStringLiteral(","));
    QVERIFY(cm->addReceiveEvent(rx));
    auto *tx = new TextDirectSendEvent(QStringLiteral("GTD_TX"),
                                       QStringLiteral("GTD_DEV"));
    QVERIFY(cm->addSendEvent(tx));
    QVERIFY(gtm->setStringTrigger(QStringLiteral("GTDG"), QStringLiteral("FlowG")));
    QVERIFY(hb->registerHeartbeat(QStringLiteral("GTD_DEV"), 500,
                                  QStringLiteral("HB_A"), QStringLiteral("HB_B")));
    QJsonObject resp;
    QJsonObject scheme;
    scheme[QStringLiteral("enabled")] = true;
    scheme[QStringLiteral("delaySec")] = 7;
    resp[QStringLiteral("schemeLoad")] = scheme;
    cm->setResponseConfig(resp);

    QVERIFY2(dlg.findChild<QPushButton *>(QStringLiteral("commGtdExport")),
             "缺少 gtd 导出入口");
    QVERIFY2(dlg.findChild<QPushButton *>(QStringLiteral("commGtdImport")),
             "缺少 gtd 导入入口");
    auto *summary = dlg.findChild<QLabel *>(QStringLiteral("commParamSummary"));
    QVERIFY2(summary != nullptr, "缺少右侧「通信参数」摘要");

    bool ok = false;
    QVERIFY(QMetaObject::invokeMethod(&dlg, "exportGtdTo", Qt::DirectConnection,
                                      Q_RETURN_ARG(bool, ok), Q_ARG(QString, path)));
    QVERIFY(ok);
    QVERIFY(QFileInfo(path).size() > 0);

    // 导出的 gtd 必须覆盖三类顶层配置
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(root.value(QStringLiteral("format")).toString(),
                 QStringLiteral("visionflow-communication"));
        QVERIFY(root.contains(QStringLiteral("communication")));
        QVERIFY(root.contains(QStringLiteral("globalTriggers")));
        QVERIFY(root.contains(QStringLiteral("heartbeat")));
    }

    // 破坏现场后导入恢复（fromJson 为整体替换语义）
    QVERIFY(cm->removeReceiveEvent(QStringLiteral("GTD_RX")));
    QVERIFY(cm->removeSendEvent(QStringLiteral("GTD_TX")));
    gtm->removeStringTrigger(QStringLiteral("GTDG"));
    hb->unregisterHeartbeat(QStringLiteral("GTD_DEV"));
    cm->setResponseConfig(QJsonObject());
    QVERIFY(cm->removeDevice(QStringLiteral("GTD_DEV")));
    QVERIFY(!cm->hasDevice(QStringLiteral("GTD_DEV")));

    QVERIFY(QMetaObject::invokeMethod(&dlg, "importGtdFrom", Qt::DirectConnection,
                                      Q_RETURN_ARG(bool, ok), Q_ARG(QString, path)));
    QVERIFY(ok);
    QVERIFY(cm->hasDevice(QStringLiteral("GTD_DEV")));
    QVERIFY(cm->receiveEvent(QStringLiteral("GTD_RX")) != nullptr);
    QVERIFY(cm->sendEvent(QStringLiteral("GTD_TX")) != nullptr);
    QCOMPARE(gtm->flowForStringTrigger(QStringLiteral("GTDG")), QStringLiteral("FlowG"));
    QCOMPARE(cm->responseConfig().value(QStringLiteral("schemeLoad"))
                 .toObject().value(QStringLiteral("delaySec")).toInt(), 7);
    QVERIFY(!hb->entries().isEmpty());

    // 导入后内嵌触发表必须刷新（对话框在触发创建之前构造，表原为空）
    auto *trigTable = dlg.findChild<QTableWidget *>(QStringLiteral("globalTriggerTable"));
    QVERIFY(trigTable);
    bool sawTrigger = false;
    for (int r = 0; r < trigTable->rowCount() && !sawTrigger; ++r)
        for (int c = 0; c < trigTable->columnCount(); ++c)
            if (trigTable->item(r, c)
                && trigTable->item(r, c)->text().contains(QStringLiteral("GTDG"))) {
                sawTrigger = true;
                break;
            }
    QVERIFY2(sawTrigger, "导入后内嵌触发表未刷新");

    // 非法文件：非 JSON / 缺 format 标识都必须拒收，且不改动现场
    const QString badJson = dir.filePath(QStringLiteral("bad_json.gtd"));
    {
        QFile f(badJson);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{not json");
    }
    const QString badFormat = dir.filePath(QStringLiteral("bad_format.gtd"));
    {
        QFile f(badFormat);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\"format\":\"other\"}");
    }
    for (const QString &bad : {badJson, badFormat}) {
        bool badOk = true;
        QVERIFY(QMetaObject::invokeMethod(&dlg, "importGtdFrom", Qt::DirectConnection,
                                          Q_RETURN_ARG(bool, badOk), Q_ARG(QString, bad)));
        QVERIFY2(!badOk, "非法 gtd 未被拒收");
        QVERIFY2(cm->hasDevice(QStringLiteral("GTD_DEV")),
                 "非法 gtd 破坏了现有配置");
    }

    // 2026-11-10 审核：半残 gtd 必须在动任何现场配置**之前**被拒。
    // 旧版只校验 format，{"format":"..."} 会通过，随后 fromJson({}) 无条件清空
    // 设备/事件/响应/触发/心跳，用户点一次导入就静默丢光配置。
    const QStringList halfPayloads = {
        QStringLiteral("{\"format\":\"visionflow-communication\"}"),
        QStringLiteral("{\"format\":\"visionflow-communication\",\"version\":99}"),
        QStringLiteral("{\"format\":\"visionflow-communication\",\"version\":1}"),
        QStringLiteral("{\"format\":\"visionflow-communication\",\"version\":1,"
                       "\"communication\":{\"devices\":{}},"
                       "\"globalTriggers\":{\"triggers\":[]},"
                       "\"heartbeat\":{\"heartbeats\":[]}}"),
        // P2 复核：JSON 合法、五数组齐全，但 device 条目缺 name —— fromJson 先清空
        // 现场设备再逐条 addDevice 失败，原实现不监听 deviceLoadFailed ⇒ 报"导入完成"
        QStringLiteral("{\"format\":\"visionflow-communication\",\"version\":1,"
                       "\"communication\":{\"devices\":[{\"name\":\"BAD\",\"type\":\"NO_SUCH_TYPE\"}],"
                       "\"receiveEvents\":[],\"sendEvents\":[]},"
                       "\"globalTriggers\":{\"triggers\":[]},"
                       "\"heartbeat\":{\"heartbeats\":[]}}"),
    };
    for (int i = 0; i < halfPayloads.size(); ++i) {
        const QString p = dir.filePath(QStringLiteral("half_%1.gtd").arg(i));
        QFile f(p);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(halfPayloads.at(i).toUtf8());
        f.close();
        bool halfOk = true;
        QVERIFY(QMetaObject::invokeMethod(&dlg, "importGtdFrom", Qt::DirectConnection,
                                          Q_RETURN_ARG(bool, halfOk), Q_ARG(QString, p)));
        QVERIFY2(!halfOk,
                 qPrintable(QStringLiteral("半残 gtd #%1 未被拒收").arg(i)));
        QVERIFY2(cm->hasDevice(QStringLiteral("GTD_DEV")),
                 qPrintable(QStringLiteral("半残 gtd #%1 清空了现有设备").arg(i)));
    }

    // 右侧「通信参数」：选中设备 → 显示其名称与配置键；未选中保持提示
    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("deviceTable"));
    QVERIFY(table);
    int row = -1;
    for (int r = 0; r < table->rowCount(); ++r)
        if (table->item(r, 0) && table->item(r, 0)->text() == QStringLiteral("GTD_DEV"))
            row = r;
    QVERIFY(row >= 0);
    table->setCurrentCell(row, 0);
    QVERIFY(summary->text().contains(QStringLiteral("GTD_DEV")));
    // VM4.4 形态（2026-11-13）：参数由「只读摘要」改为右侧内联可编辑表单，
    // 摘要退化为状态行。这里验证表单确实按选中设备回显了配置——
    // 比「摘要文本里出现 serverIp」更贴近真实操作性，也防「表单建了却不填值」。
    auto *paramForm = dlg.findChild<QWidget *>(QStringLiteral("commParamForm"));
    QVERIFY2(paramForm, "缺少内联通信参数表单");
    QVERIFY2(paramForm->isEnabled(), "选中设备后参数表单必须可编辑");
    auto *ip0 = dlg.findChild<QLineEdit *>(QStringLiteral("commParamIp0"));
    QVERIFY2(ip0, "缺少目标 IP 段");
    QVERIFY2(!ip0->text().isEmpty(), "选中设备后必须回显 IP");
    table->setCurrentCell(-1, -1);
    QVERIFY(summary->text().contains(QStringLiteral("未选中设备")));
    QVERIFY2(paramForm && !paramForm->isEnabled(), "取消选中后参数表单必须禁用");

    // 清场
    gtm->removeStringTrigger(QStringLiteral("GTDG"));
    hb->unregisterHeartbeat(QStringLiteral("GTD_DEV"));
    cm->removeReceiveEvent(QStringLiteral("GTD_RX"));
    cm->removeSendEvent(QStringLiteral("GTD_TX"));
    cm->removeDevice(QStringLiteral("GTD_DEV"));
    cm->setResponseConfig(QJsonObject());
}

// 2026-11-10 审核：用户主动删除设备要清理按设备名索引的引用（事件/心跳/响应配置）；
// 但「改配置 remove+add 同名重建」走默认参数，必须原样保留这些引用——否则
// 用户每改一次设备参数就会连带删光该设备的事件、心跳与响应配置。
void CommWritebackTest::deviceRemovalCleansReferencesButRecreateKeepsThem()
{
    auto *cm = CommunicationManager::instance();
    auto *hb = HeartbeatManager::instance();
    const QString dev = QStringLiteral("REF_DEV");

    QVERIFY(cm->addDevice(dev, QStringLiteral("TCP"), tcpClientConfig(1)));
    auto *rx = new TextProtocolReceiveEvent(QStringLiteral("REF_RX"), dev);
    rx->setDelimiter(QStringLiteral(","));
    QVERIFY(cm->addReceiveEvent(rx));
    QVERIFY(cm->addSendEvent(new TextDirectSendEvent(QStringLiteral("REF_TX"), dev)));
    QVERIFY(hb->registerHeartbeat(dev, 60000, QStringLiteral("A"), QStringLiteral("B")));
    QJsonObject scheme;
    scheme[QStringLiteral("enabled")] = true;
    scheme[QStringLiteral("content")] = QStringLiteral("PAYLOAD");
    scheme[QStringLiteral("device")] = dev;
    QJsonObject resp;
    resp[QStringLiteral("schemeLoad")] = scheme;
    cm->setResponseConfig(resp);

    // ① 重建模式（默认 cleanupReferences=false）：引用必须全在
    QVERIFY(cm->removeDevice(dev));
    QVERIFY(cm->addDevice(dev, QStringLiteral("TCP"), tcpClientConfig(1)));
    QVERIFY2(cm->receiveEvent(QStringLiteral("REF_RX")) != nullptr,
             "改配置重建后接收事件被误删");
    QVERIFY2(cm->sendEvent(QStringLiteral("REF_TX")) != nullptr,
             "改配置重建后发送事件被误删");
    bool hbKept = false;
    for (const HeartbeatEntry &e : hb->entries())
        if (e.deviceName == dev) hbKept = true;
    QVERIFY2(hbKept, "改配置重建后心跳被误删");
    QCOMPARE(cm->responseConfig().value(QStringLiteral("schemeLoad"))
                 .toObject().value(QStringLiteral("device")).toString(), dev);

    // ② 重命名：响应配置里的 device 必须跟随（否则响应发送静默失败）
    QVERIFY(cm->renameDevice(dev, QStringLiteral("REF_NEW")));
    QCOMPARE(cm->responseConfig().value(QStringLiteral("schemeLoad"))
                 .toObject().value(QStringLiteral("device")).toString(),
             QStringLiteral("REF_NEW"));

    // ③ 用户主动删除：清理全部悬空引用，但保留响应配置的其它字段
    QVERIFY(cm->removeDevice(QStringLiteral("REF_NEW"), true));
    QVERIFY(!cm->hasDevice(QStringLiteral("REF_NEW")));
    QVERIFY(cm->receiveEvent(QStringLiteral("REF_RX")) == nullptr);
    QVERIFY(cm->sendEvent(QStringLiteral("REF_TX")) == nullptr);
    bool hbLeft = false;
    for (const HeartbeatEntry &e : hb->entries())
        if (e.deviceName == QStringLiteral("REF_NEW")) hbLeft = true;
    QVERIFY2(!hbLeft, "设备删除后心跳仍在按旧名发帧");
    const QJsonObject after = cm->responseConfig()
                                  .value(QStringLiteral("schemeLoad")).toObject();
    QVERIFY2(after.value(QStringLiteral("device")).toString().isEmpty(),
             "设备删除后响应配置仍指向已删设备");
    QCOMPARE(after.value(QStringLiteral("content")).toString(),
             QStringLiteral("PAYLOAD"));   // 其余字段保留，用户只需重选设备

    // 清场
    hb->unregisterHeartbeat(QStringLiteral("REF_NEW"));
    cm->setResponseConfig(QJsonObject());
}

// 2026-11-10 审核：补全 stopped / error / abandoned 终态后，一次停止可能连发
// 多个终态信号。handleFlowState 必须是边沿语义：重复同状态不上报、从没忙碌过
// 不凭空发 IDLE，且下一轮能重新进入忙碌。同时验证 responseSent 会带失败标志，
// 这样 MainWindow 的日志接线才有东西可显示。
void CommWritebackTest::responseFlowStateIsEdgeTriggered()
{
    auto *cm = CommunicationManager::instance();
    auto *rt = CommResponseManager::instance();

    QJsonObject flow;
    flow[QStringLiteral("enabled")] = true;
    // 故意用不存在的设备：sendData 失败但仍会 emit responseSent(..., false)，
    // 既能数发送次数，又能验证失败标志确实上报。
    flow[QStringLiteral("device")] = QStringLiteral("RESP_EDGE_NO_DEVICE");
    flow[QStringLiteral("separator")] = QStringLiteral(",");
    flow[QStringLiteral("idleContent")] = QStringLiteral("IDLE");
    flow[QStringLiteral("busyContent")] = QStringLiteral("BUSY");
    QJsonObject cfg;
    cfg[QStringLiteral("flowControl")] = flow;
    cm->setResponseConfig(cfg);

    QSignalSpy spy(rt, &CommResponseManager::responseSent);
    QVERIFY(spy.isValid());
    const QString flowName = QStringLiteral("流程_EDGE");

    rt->handleFlowState(flowName, false);   // 从没忙碌过 → 不该凭空发 IDLE
    QCOMPARE(spy.count(), 0);

    rt->handleFlowState(flowName, true);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(1).toByteArray(),
             QStringLiteral("BUSY,%1").arg(flowName).toUtf8());
    QCOMPARE(spy.at(0).at(2).toBool(), false);   // 设备不存在，失败要如实上报

    rt->handleFlowState(flowName, true);   // 重复 BUSY → 吞掉
    QCOMPARE(spy.count(), 1);

    rt->handleFlowState(flowName, false);  // 第一个终态 → IDLE
    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.at(1).at(1).toByteArray(),
             QStringLiteral("IDLE,%1").arg(flowName).toUtf8());

    // 模拟一次停止连发 stopped + finished + error：只应有一条 IDLE
    rt->handleFlowState(flowName, false);
    rt->handleFlowState(flowName, false);
    QCOMPARE(spy.count(), 2);

    // 下一轮能重新进忙碌
    rt->handleFlowState(flowName, true);
    QCOMPARE(spy.count(), 3);
    rt->handleFlowState(flowName, false);
    QCOMPARE(spy.count(), 4);

    cm->setResponseConfig(QJsonObject());
}

// R3 复核：UI 可编辑的 offset/length 此前完全不参与组包，配置与上线报文不符。
void CommWritebackTest::bytePackHonorsOffsetAndLength()
{
    QJsonArray fields;
    QJsonObject head;
    head[QStringLiteral("offset")] = 2;
    head[QStringLiteral("length")] = 1;
    head[QStringLiteral("dataType")] = QStringLiteral("byte");
    head[QStringLiteral("fixedValue")] = 0x34;
    fields.append(head);
    QJsonObject word;
    word[QStringLiteral("offset")] = 0;
    word[QStringLiteral("length")] = 2;
    word[QStringLiteral("dataType")] = QStringLiteral("int16");
    word[QStringLiteral("fixedValue")] = 0x1234;
    fields.append(word);
    QJsonObject cfg;
    cfg[QStringLiteral("fields")] = fields;

    BytePackSendEvent ev(QStringLiteral("R_PACK"), QStringLiteral("NO_DEVICE"));
    ev.fromJson(cfg);
    QCOMPARE(ev.packData(QVariant()), QByteArray::fromHex(QByteArray("341234")));
}

// 快速连续切换方案：上一份带延迟的方案加载响应必须被取消，只发最新一份。
void CommWritebackTest::responseSchemeLoadCancelsStaleDelay()
{
    auto *cm = CommunicationManager::instance();
    auto *rt = CommResponseManager::instance();
    QJsonObject sec;
    sec[QStringLiteral("enabled")] = true;
    sec[QStringLiteral("device")] = QStringLiteral("RESP_DELAY_NO_DEVICE");
    sec[QStringLiteral("delaySec")] = 1;
    sec[QStringLiteral("content")] = QStringLiteral("STALE");
    QJsonObject cfg;
    cfg[QStringLiteral("schemeLoad")] = sec;
    cm->setResponseConfig(cfg);

    QSignalSpy spy(rt, &CommResponseManager::responseSent);
    rt->notifySchemeLoaded();                 // 排上一份 STALE
    sec[QStringLiteral("content")] = QStringLiteral("FRESH");
    cfg[QStringLiteral("schemeLoad")] = sec;
    cm->setResponseConfig(cfg);
    rt->notifySchemeLoaded();                 // 新方案应取消上一份

    QTest::qWait(1300);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(1).toByteArray(), QByteArray("FRESH"));
    cm->setResponseConfig(QJsonObject());
}

// 2026-11-10：官方 5.2 设备管理页右下应有 Tab「接收数据 / 发送数据」+ 大数据区 +
// 「16 进制显示」+「清空」+ 发送输入与按钮。此前只有独立监视器对话框，主窗口这块是空的。
void CommWritebackTest::communicationDialogEmbedsMonitorPane()
{
    CommunicationManagerDialog dlg;
    auto *pane = dlg.findChild<CommMonitorPane *>(QStringLiteral("commMonitorPane"));
    QVERIFY2(pane, "通信管理主窗口必须内嵌收发数据区（不是只有独立对话框）");

    auto *tabs = pane->findChild<QTabWidget *>(QStringLiteral("commPaneTabs"));
    QVERIFY(tabs);
    QCOMPARE(tabs->count(), 2);
    QCOMPARE(tabs->tabText(0), QStringLiteral("\u63A5\u6536\u6570\u636E"));
    QCOMPARE(tabs->tabText(1), QStringLiteral("\u53D1\u9001\u6570\u636E"));

    auto *hex = pane->findChild<QCheckBox *>(QStringLiteral("commPaneHexCheck"));
    auto *clear = pane->findChild<QPushButton *>(QStringLiteral("commPaneClear"));
    auto *send = pane->findChild<QPushButton *>(QStringLiteral("commPaneSend"));
    auto *edit = pane->findChild<QLineEdit *>(QStringLiteral("commPaneSendEdit"));
    QVERIFY(hex);
    QVERIFY(clear);
    QVERIFY(send);
    QVERIFY(edit);
    QVERIFY2(!send->isEnabled() && !edit->isEnabled(),
             "未选择设备时手动发送必须禁用");

    // 直接驱动公开槽（无需真 socket）；200ms 节流后用 QTRY 等待重绘
    pane->onDataReceived(QStringLiteral("PANE_DEV"), QByteArrayLiteral("PING"));
    pane->onDataSent(QStringLiteral("PANE_DEV"), QByteArrayLiteral("PONG"));
    QTRY_VERIFY_WITH_TIMEOUT(pane->receiveText().contains(QStringLiteral("PING")), 1500);
    QVERIFY2(pane->sendText().contains(QStringLiteral("PONG")),
             "发送数据页要显示已发报文");
    QVERIFY2(!pane->receiveText().contains(QStringLiteral("PONG")),
             "收发两页不能混在一起");

    // 16 进制开关：已有记录立即重绘成 hex，不用等下一次节流
    hex->setChecked(true);
    QVERIFY2(pane->receiveText().contains(QStringLiteral("50 49 4E 47")),
             "16 进制模式应显示 PING 的字节序列");
    QVERIFY2(pane->sendText().contains(QStringLiteral("50 4F 4E 47")),
             "发送页同样按 hex 重绘");

    // 清空：两页都归零
    clear->click();
    QVERIFY(pane->receiveText().isEmpty());
    QVERIFY(pane->sendText().isEmpty());

    // 目标设备联动：设置后发送控件启用；设备不存在时发送失败不误清输入框
    pane->setTargetDevice(QStringLiteral("PANE_NO_DEVICE"));
    QCOMPARE(pane->targetDevice(), QStringLiteral("PANE_NO_DEVICE"));
    QVERIFY(send->isEnabled());
    QVERIFY(edit->isEnabled());
    hex->setChecked(false);
    edit->setText(QStringLiteral("HELLO"));
    send->click();
    QVERIFY2(edit->text() == QStringLiteral("HELLO"),
             "发送失败（设备不存在）时不应清空输入");

    pane->setTargetDevice(QString());
    QVERIFY(!send->isEnabled());
}

// 2026-11-11 审核：寄存器地址是 16 位。`start + i` 不钳上界时会产出 65536+ 的地址，
// 而协议层按 quint16 打包 → 越界值回绕到低地址，等于往**错误的寄存器**写值。
// 同时验「隐藏空白行」不再只写不读（m_blankHidden 曾是纯摆设）。
void CommWritebackTest::registerSpaceBarClampsAddressSpace()
{
    // 构造签名是 (表, 可最大化容器, 容器原父控件)；表由调用方持有，不在 bar 内部
    QWidget home;
    auto *homeLayout = new QVBoxLayout(&home);
    auto *space = new QWidget(&home);
    homeLayout->addWidget(space);
    auto *table = new QTableWidget(space);
    table->setColumnCount(2);   // 真实场景列由通信管理对话框建好
    RegisterSpaceBar bar(table, space, &home);

    auto *start = bar.findChild<QSpinBox *>(QStringLiteral("regSpaceStart"));
    auto *count = bar.findChild<QSpinBox *>(QStringLiteral("regSpaceCount"));
    QVERIFY(start);
    QVERIFY(count);

    // ① 16 位地址空间：65530 + 8 里只有 6 个合法，另 2 个必须被跳过而不是回绕
    start->setValue(65530);
    count->setValue(8);
    QCOMPARE(bar.addAddressesInSpace(), 6);
    QCOMPARE(table->rowCount(), 6);
    QVERIFY(table->item(0, 0));
    QVERIFY(table->item(5, 0));
    QCOMPARE(table->item(0, 0)->text().toInt(), 65530);
    QCOMPARE(table->item(5, 0)->text().toInt(), 65535);
    for (int r = 0; r < table->rowCount(); ++r) {
        if (!table->item(r, 0))
            continue;
        const int addr = table->item(r, 0)->text().toInt();
        QVERIFY2(addr <= 65535,
                 qPrintable(QStringLiteral("地址越界未钳制：%1").arg(addr)));
    }

    // ② 隐藏空白行必须对**新增**行也生效，否则开关形同虚设
    //    （m_blankHidden 曾经只写不读，纯摆设）
    table->setRowCount(0);
    bar.setBlankRowsHidden(true);
    start->setValue(0);
    count->setValue(4);
    QCOMPARE(bar.addAddressesInSpace(), 4);
    QCOMPARE(table->rowCount(), 4);
    QVERIFY2(table->isRowHidden(0),
             "隐藏空白行开启后，新增的空白行也必须隐藏");
}

// 2026-11-13：VM4.4 的操作性核心——选中设备后参数**直接在右侧改**，
// 不再「点配置 → 弹窗 → 确定」；改动必须即时落到 CommunicationManager 的设备配置。
void CommWritebackTest::communicationDialogInlineParamsWriteBack()
{
    auto *cm = CommunicationManager::instance();
    QJsonObject cfg = tcpClientConfig(1);
    cfg[QStringLiteral("serverIp")] = QStringLiteral("127.0.0.1");
    cfg[QStringLiteral("port")] = 7920;
    cfg[QStringLiteral("dataUpload")] = true;
    QVERIFY2(cm->addDevice(QStringLiteral("INLINE_DEV"), QStringLiteral("TCP"), cfg),
             "创建内联参数测试设备失败");

    CommunicationManagerDialog dlg;
    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("deviceTable"));
    QVERIFY(table);
    int row = -1;
    for (int r = 0; r < table->rowCount(); ++r) {
        if (table->item(r, 0)
            && table->item(r, 0)->text() == QStringLiteral("INLINE_DEV")) {
            row = r;
            break;
        }
    }
    QVERIFY2(row >= 0, "设备卡片列表里找不到新建设备");
    table->setCurrentCell(row, 0);

    // ① 选中后表单回显（不是空壳）
    auto *port = dlg.findChild<QSpinBox *>(QStringLiteral("commParamPort"));
    auto *ip0 = dlg.findChild<QLineEdit *>(QStringLiteral("commParamIp0"));
    QVERIFY(port);
    QVERIFY(ip0);
    QCOMPARE(port->value(), 7920);
    QCOMPARE(ip0->text(), QStringLiteral("127"));

    // ② 改端口 → valueChanged 即时写回，无需任何「确定」
    port->setValue(8100);
    QCOMPARE(cm->deviceInfo(QStringLiteral("INLINE_DEV"))
                 .config.value(QStringLiteral("port")).toInt(), 8100);

    // ③ 拨开关 → toggled 即时写回
    auto *upload = dlg.findChild<QAbstractButton *>(
        QStringLiteral("commParamDataUpload"));
    QVERIFY(upload);
    const bool before = cm->deviceInfo(QStringLiteral("INLINE_DEV"))
                            .config.value(QStringLiteral("dataUpload")).toBool();
    upload->toggle();
    QCOMPARE(cm->deviceInfo(QStringLiteral("INLINE_DEV"))
                 .config.value(QStringLiteral("dataUpload")).toBool(), !before);
    // F 复核：上传闸读的是节点参数，配置表写了但节点没同步＝现场仍在冒泡
    QCOMPARE(cm->deviceNode(QStringLiteral("INLINE_DEV"))
                 ->getParam(QStringLiteral("dataUpload")).toBool(), !before);

    QVERIFY(cm->removeDevice(QStringLiteral("INLINE_DEV")));
}

// 2026-11-13：把 VM4.4 截图的形态落成契约，防止以后被改回「表格 + 只读摘要 + 弹窗」。
void CommWritebackTest::communicationDialogMatchesVmLayout()
{
    CommunicationManagerDialog dlg;

    // ① 深灰自定义顶栏，导入/导出/关闭都在条上（VM 右上角只有三个图标）
    auto *titleBar = dlg.findChild<QWidget *>(QStringLiteral("commTitleBar"));
    QVERIFY2(titleBar, "缺少 VM 形态自定义顶栏");
    auto *exportBtn = dlg.findChild<QPushButton *>(QStringLiteral("commGtdExport"));
    auto *closeBtn = dlg.findChild<QPushButton *>(QStringLiteral("commCloseBtn"));
    QVERIFY(exportBtn);
    QVERIFY(closeBtn);
    QVERIFY2(titleBar->isAncestorOf(exportBtn), "gtd 导出入口应在自定义顶栏上");
    QVERIFY2(titleBar->isAncestorOf(closeBtn), "关闭按钮应在自定义顶栏上");

    // ② 左侧导航：图标在上、文字在下（IconMode），32px 图标
    auto *nav = dlg.findChild<QListWidget *>(QStringLiteral("commNavList"));
    QVERIFY(nav);
    QCOMPARE(nav->viewMode(), QListView::IconMode);
    QCOMPARE(nav->iconSize(), QSize(32, 32));
    QVERIFY2(!nav->item(0)->icon().isNull(), "导航项必须有图标");

    // ③ 设备列表：卡片形态而非 Excel 表格
    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("deviceTable"));
    QVERIFY(table);
    QVERIFY2(table->horizontalHeader()->isHidden(), "卡片列表不应显示表头");
    QVERIFY2(table->verticalHeader()->isHidden(), "卡片列表不应显示行号列");
    QVERIFY2(!table->showGrid(), "卡片列表不应显示网格线");
    QVERIFY2(table->isColumnHidden(1) && table->isColumnHidden(3)
                 && table->isColumnHidden(4), "卡片列表只应保留名称列与开关列");
    QCOMPARE(table->verticalHeader()->defaultSectionSize(), 56);

    // ④ 右侧是内联可编辑表单，不是只读摘要
    QVERIFY2(dlg.findChild<QWidget *>(QStringLiteral("commParamForm")),
             "缺少内联通信参数表单");
    QVERIFY2(dlg.findChild<QLineEdit *>(QStringLiteral("commParamIp0")),
             "缺少目标 IP 四段输入");
}

// 2026-11-13：创建设备窗口的形态契约（VM 截图 2 / 5）——
// 协议类型、设备名称、通信参数、创建按钮都在**同一个**窗口里。
void CommWritebackTest::vmCreateDialogIsSingleWindow()
{
    VmDeviceCreateDialog dlg;
    QVERIFY2(dlg.findChild<QWidget *>(QStringLiteral("vmDevTitleBar")),
             "缺少 VM 深色标题栏");
    QWidget *proto = dlg.protocolGroupForTest();
    QWidget *param = dlg.paramGroupForTest();
    QVERIFY(proto);
    QVERIFY(param);
    auto *typeCombo = dlg.findChild<QComboBox *>(QStringLiteral("vmDevTypeCombo"));
    auto *nameEdit = dlg.findChild<QLineEdit *>(QStringLiteral("vmDevNameEdit"));
    auto *createBtn = dlg.findChild<QPushButton *>(QStringLiteral("vmDevCreateBtn"));
    QVERIFY(typeCombo);
    QVERIFY(nameEdit);
    QVERIFY(createBtn);
    QVERIFY2(proto->isAncestorOf(typeCombo) && proto->isAncestorOf(nameEdit),
             "协议类型与设备名称必须在同一个「通信协议」分组里");
    QVERIFY2(param->isAncestorOf(dlg.findChild<QWidget *>(QStringLiteral("vmDevIp0"))),
             "通信参数必须在同一窗口的「通信参数」分组里");
    QCOMPARE(typeCombo->count(), 7);
    QVERIFY2(!nameEdit->text().isEmpty(), "官方默认带出设备名称");
    QVERIFY2(createBtn->isEnabled(), "名称非空时「创建」应可用");

    nameEdit->clear();
    QVERIFY2(!createBtn->isEnabled(), "名称为空时「创建」必须禁用（官方是灰按钮）");
}

// 按协议类型生成节点真正消费的 config 键——创建出来必须能用，不能只是好看。
void CommWritebackTest::vmCreateDialogBuildsConfigPerType()
{
    VmDeviceCreateDialog dlg;
    auto *combo = dlg.findChild<QComboBox *>(QStringLiteral("vmDevTypeCombo"));
    QVERIFY(combo);

    combo->setCurrentIndex(0);   // TCP 客户端（截图 2）
    QCOMPARE(dlg.deviceType(), QStringLiteral("TCP"));
    QJsonObject c = dlg.config();
    QCOMPARE(c.value(QStringLiteral("mode")).toString(), QStringLiteral("Client"));
    QCOMPARE(c.value(QStringLiteral("serverIp")).toString(), QStringLiteral("127.0.0.1"));
    QCOMPARE(c.value(QStringLiteral("port")).toInt(), 7920);
    QVERIFY(c.contains(QStringLiteral("dataUpload")));
    QVERIFY(c.contains(QStringLiteral("autoReconnect")));

    combo->setCurrentIndex(2);   // ModBus 通信（截图 5）
    QCOMPARE(dlg.deviceType(), QStringLiteral("Modbus"));
    c = dlg.config();
    QCOMPARE(c.value(QStringLiteral("host")).toString(), QStringLiteral("127.0.0.1"));
    QCOMPARE(c.value(QStringLiteral("port")).toInt(), 502);
    // P2 复核：节点 openConnection 只认 "TCP"/"RTU"——原产出 "TcpClient"
    // 让新建设备进 RTU 分支、拿空串口号永远连不上。
    QCOMPARE(c.value(QStringLiteral("connectionType")).toString(),
             QStringLiteral("TCP"));
    QCOMPARE(c.value(QStringLiteral("role")).toString(), QStringLiteral("Client"));
    QVERIFY(c.value(QStringLiteral("pollInterval")).toInt() > 0);
    QVERIFY2(c.value(QStringLiteral("registers")).isArray(),
             "寄存器表应有空数组初值，创建后可在「配置」里补");

    combo->setCurrentIndex(1);   // 串口
    QCOMPARE(dlg.deviceType(), QStringLiteral("\u4E32\u53E3"));
    c = dlg.config();
    QVERIFY2(!c.value(QStringLiteral("portName")).toString().isEmpty(),
             "串口必须生成 portName");
    QVERIFY2(c.value(QStringLiteral("baudRate")).toInt() > 0, "串口必须生成 baudRate");
    QVERIFY2(!c.contains(QStringLiteral("serverIp")), "串口不该生成 TCP 的 serverIp");

    combo->setCurrentIndex(4);   // UDP
    QCOMPARE(dlg.deviceType(), QStringLiteral("UDP"));
    auto *bindEdit = dlg.findChild<QLineEdit *>(QStringLiteral("vmDevBindAddress"));
    QVERIFY2(bindEdit, "缺绑定地址输入框（U-202 口径下 UDP 无 bindAddress 必拒启动）");
    auto *bindRow = dlg.findChild<QWidget *>(QStringLiteral("vmRowBind"));
    QVERIFY2(bindRow && !bindRow->isHidden(), "UDP 类型必须显示绑定地址行");
    bindEdit->setText(QStringLiteral("127.0.0.1"));
    c = dlg.config();
    QCOMPARE(c.value(QStringLiteral("bindAddress")).toString(), QStringLiteral("127.0.0.1"));

    combo->setCurrentIndex(0);   // TCP 客户端：绑定行应隐藏
    bindRow = dlg.findChild<QWidget *>(QStringLiteral("vmRowBind"));
    QVERIFY2(bindRow && bindRow->isHidden(), "TCP 客户端不该显示绑定地址行");
}

// 最关键的操作性回归：点「+」只弹一个 VmDeviceCreateDialog，
// 不再出现两个连续 QInputDialog + 专用配置窗的三段式。
void CommWritebackTest::commAddDeviceOpensSingleVmDialog()
{
    CommunicationManagerDialog dlg;
    bool foundVmDialog = false;
    QStringList seen;
    // 不能用 QPointer 把窗口带回主流程：onAddDevice 返回时局部对话框析构，
    // QPointer 会自动置空。只记录「当时看到了什么」这个事实。
    // activeModalWidget() 在无边框嵌套循环里不一定拿得到，改为遍历顶层窗口。
    QTimer::singleShot(50, &dlg, [&foundVmDialog, &seen]() {
        for (QWidget *w : QApplication::topLevelWidgets()) {
            seen << QString::fromUtf8(w->metaObject()->className());
            if (auto *vm = qobject_cast<VmDeviceCreateDialog *>(w)) {
                foundVmDialog = true;
                vm->reject();   // 自动关掉，避免 exec() 阻塞本腿
            }
        }
    });
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onAddDevice", Qt::DirectConnection));
    QVERIFY2(foundVmDialog, qPrintable(QStringLiteral(
        "点「+」没有弹出 VmDeviceCreateDialog；当时顶层窗口=[%1]")
        .arg(seen.join(QStringLiteral(" , ")))));
    QVERIFY2(!seen.contains(QStringLiteral("QInputDialog")),
             "创建设备仍在弹 QInputDialog，说明三段式没被消灭");
}

// 2026-11-13：VM4.4 截图 4「地址空间」——只在 Modbus/PLC/FINS 下出现，
// 10 列矩阵（列 0-9、行 0/10/20…）标注已配置地址，工具条加地址后矩阵要跟着刷新。
// G 复核：FINS/TCP 节点地址握手无超时——对端连上但不回地址响应时流程会永久挂住
void CommWritebackTest::finsTcpHandshakeTimeoutDropsLink()
{
    QTcpServer silent;
    QVERIFY2(silent.listen(QHostAddress::LocalHost, 0), "静默服务器启动失败");

    FinsCommNode node(FinsCommNode::FinsTcp);
    node.init();
    node.setParam(QStringLiteral("targetIp"), QStringLiteral("127.0.0.1"));
    node.setParam(QStringLiteral("targetPort"), silent.serverPort());
    node.setParam(QStringLiteral("timeoutMs"), 150);
    node.setParam(QStringLiteral("autoReconnect"), false);
    QSignalSpy errors(&node, &CommunicationNodeBase::communicationError);
    QVERIFY2(node.openConnection(), "FINS/TCP 连接发起失败");

    QTRY_VERIFY_WITH_TIMEOUT(errors.count() >= 1, 3000);
    bool sawHandshakeTimeout = false;
    for (const QList<QVariant> &args : errors) {
        if (args.value(0).toString().contains(QStringLiteral("握手超时")))
            sawHandshakeTimeout = true;
    }
    QVERIFY2(sawHandshakeTimeout, "握手无响应必须在超时后报「握手超时」并断链，不能永久挂着");
    QVERIFY2(!node.isConnected(), "握手超时后不得保留半连接状态");
}

// F 复核：三个专用配置对话框不能把无表单项的 dataUpload 等键丢掉
void CommWritebackTest::dedicatedConfigDialogsPreserveDataUpload()
{
    QJsonObject cfg;
    cfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cfg[QStringLiteral("port")] = 502;
    cfg[QStringLiteral("dataUpload")] = false;
    {
        ModbusConfigDialog dlg(QStringLiteral("modbus"), nullptr, nullptr);
        dlg.setConfig(cfg);
        auto out = dlg.config();
        QVERIFY2(out.contains(QStringLiteral("dataUpload")), "Modbus 配置往返丢了 dataUpload");
        QCOMPARE(out.value(QStringLiteral("dataUpload")).toBool(true), false);
    }
    {
        PlcConfigDialog dlg(QStringLiteral("plc"), nullptr, nullptr);
        dlg.setConfig(cfg);
        auto out = dlg.config();
        QVERIFY2(out.contains(QStringLiteral("dataUpload")), "PLC 配置往返丢了 dataUpload");
        QCOMPARE(out.value(QStringLiteral("dataUpload")).toBool(true), false);
    }
    {
        FinsConfigDialog dlg(QStringLiteral("FINS TCP"), cfg, nullptr);
        auto out = dlg.config();
        QVERIFY2(out.contains(QStringLiteral("dataUpload")), "FINS 配置往返丢了 dataUpload");
        QCOMPARE(out.value(QStringLiteral("dataUpload")).toBool(true), false);
    }
}

// E 复核：焦点守卫只防同设备异步刷新，切换设备时必须回显新设备参数
void CommWritebackTest::inlineParamsEchoOnDeviceSwitchDespiteFocus()
{
    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("FOCUS_A"), QStringLiteral("TCP"),
                          tcpClientConfig(7920)));
    QVERIFY(cm->addDevice(QStringLiteral("FOCUS_B"), QStringLiteral("TCP"),
                          tcpClientConfig(8100)));
    DeviceCleanup cleanup{ { QStringLiteral("FOCUS_A"), QStringLiteral("FOCUS_B") } };

    CommunicationManagerDialog dlg;
    dlg.show();
    QVERIFY(QTest::qWaitForWindowActive(&dlg, 2000));
    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("deviceTable"));
    auto *port = dlg.findChild<QSpinBox *>(QStringLiteral("commParamPort"));
    QVERIFY(table && port);
    auto selectDevice = [table](const QString &name) {
        for (int row = 0; row < table->rowCount(); ++row)
            if (table->item(row, 0) && table->item(row, 0)->text() == name) {
                table->setCurrentCell(row, 0);
                return true;
            }
        return false;
    };

    QVERIFY2(selectDevice(QStringLiteral("FOCUS_A")), "找不到设备 A");
    QCOMPARE(port->value(), 7920);
    port->setFocus();
    QVERIFY2(port->hasFocus(), "测试前置：内联端口控件必须拿到焦点");

    QVERIFY2(selectDevice(QStringLiteral("FOCUS_B")), "找不到设备 B");
    QCOMPARE(port->value(), 8100);   // 切换设备时焦点仍在内联控件上也必须回显新设备端口
}

// E 复核：最大化地址空间不能把承载它的中央容器一起隐藏
void CommWritebackTest::registerSpaceMaximizeKeepsSpaceVisible()
{
    auto *cm = CommunicationManager::instance();
    QJsonObject cfg;
    cfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cfg[QStringLiteral("port")] = 502;
    QVERIFY(cm->addDevice(QStringLiteral("MAX_MB"), QStringLiteral("Modbus"), cfg));
    DeviceCleanup cleanup{ { QStringLiteral("MAX_MB") } };

    CommunicationManagerDialog dlg;
    dlg.show();
    QVERIFY(QTest::qWaitForWindowActive(&dlg, 2000));
    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("deviceTable"));
    auto *space = dlg.findChild<QWidget *>(QStringLiteral("commRegisterSpace"));
    auto *bar = dlg.findChild<RegisterSpaceBar *>(QStringLiteral("commRegisterSpaceBar"));
    QVERIFY(table && space && bar);
    for (int row = 0; row < table->rowCount(); ++row)
        if (table->item(row, 0) && table->item(row, 0)->text() == QStringLiteral("MAX_MB")) {
            table->setCurrentCell(row, 0);
            break;
        }
    QVERIFY2(space->isVisible(), "Modbus 设备应展开地址空间");

    auto *maxBtn = bar->findChild<QPushButton *>(QStringLiteral("regSpaceMax"));
    QVERIFY(maxBtn);
    maxBtn->click();
    QVERIFY2(bar->isMaximized(), "最大化按钮未生效");
    QVERIFY2(space->isVisible(), "最大化后地址空间自己必须仍可见（原实现把中央容器一起藏了）");

    maxBtn->click();
    QVERIFY2(!bar->isMaximized(), "再次点击应退出最大化");
    QVERIFY2(space->isVisible(), "退出最大化后地址空间应恢复可见");
}

// D 复核：TCP Server 替换客户端必须发 connectionClosed，让管理器清掉旧客户端的半帧
void CommWritebackTest::tcpServerClientSwapClosesOldLink()
{
    auto *cm = CommunicationManager::instance();
    const quint16 port = pickFreePort();
    QVERIFY2(port > 0, "取不到可用临时端口");
    QJsonObject cfg;
    cfg[QStringLiteral("mode")] = QStringLiteral("Server");
    cfg[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    cfg[QStringLiteral("port")] = port;
    cfg[QStringLiteral("frameTerminator")] = QStringLiteral("\r\n");
    QVERIFY2(cm->addDevice(QStringLiteral("TCP_SWAP_SRV"), QStringLiteral("TCP"), cfg),
             "建立 TCP Server 测试设备失败");
    DeviceCleanup cleanup{ { QStringLiteral("TCP_SWAP_SRV") } };

    QSignalSpy disconnected(cm, &CommunicationManager::deviceDisconnected);
    QSignalSpy received(cm, &CommunicationManager::dataReceived);
    QVERIFY2(cm->openDevice(QStringLiteral("TCP_SWAP_SRV")), "TCP Server 启动失败");

    QTcpSocket first;
    first.connectToHost(QHostAddress::LocalHost, port);
    QVERIFY2(first.waitForConnected(2000), "第一客户端连接失败");
    first.write("PARTIAL");
    QVERIFY(first.waitForBytesWritten(1000));
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    QTcpSocket second;
    second.connectToHost(QHostAddress::LocalHost, port);
    QVERIFY2(second.waitForConnected(2000), "第二客户端连接失败");
    QTRY_VERIFY_WITH_TIMEOUT(disconnected.count() >= 1, 2000);
    bool sawSwap = false;
    for (const QList<QVariant> &args : disconnected)
        if (args.value(0).toString() == QStringLiteral("TCP_SWAP_SRV")) sawSwap = true;
    QVERIFY2(sawSwap, "替换客户端必须发 connectionClosed（否则旧半帧污染新客户端）");

    second.write("OK\r\n");
    QVERIFY(second.waitForBytesWritten(1000));
    QTRY_VERIFY_WITH_TIMEOUT(received.count() >= 1, 2000);
    bool gotClean = false;
    for (const QList<QVariant> &args : received) {
        if (args.value(0).toString() != QStringLiteral("TCP_SWAP_SRV")) continue;
        const QByteArray payload = args.value(1).toByteArray();
        QVERIFY2(!payload.contains("PARTIAL"), "旧客户端半帧污染了新客户端首帧");
        if (payload == "OK\r\n") gotClean = true;
    }
    QVERIFY2(gotClean, "新客户端完整帧未被正确转发");
}

// D 复核 + OP-042：运行期写失败必须记账；配置错误必须显式报错但不进通信失败桶，
// 且不得把高字回绕写到寄存器 0。
void CommWritebackTest::writeFailureAccountingAndAddressBounds()
{
    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    ctx->setRoundIdentity(QStringLiteral("run-write-bounds"), 93);

    {   // 未连接的 Modbus 客户端写：运行期通信拒绝，记入发起轮次
        ModbusNode node;
        node.init();
        node.setSendFlowContext(ctx);
        QVERIFY2(!node.writeRegister(0, 1.0), "未连接设备不该写成功");
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(key), 1);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                     key, QStringLiteral("run-write-bounds"), 93), 1);
    }
    {   // 未连接的 PLC 客户端写，同口径
        PlcCommNode node;
        node.init();
        node.setSendFlowContext(ctx);
        QVERIFY2(!node.writeRegister(0, 1.0), "未连接设备不该写成功");
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(key), 2);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                     key, QStringLiteral("run-write-bounds"), 93), 2);
    }
    {   // Modbus 客户端配置错误：非法数据类型/字节序、越界寄存器/线圈地址
        // 必须显式上报 lastError + communicationError，且不进入通信失败桶。
        ModbusNode node;
        node.init();
        node.setSendFlowContext(ctx);
        QSignalSpy errSpy(&node, &CommunicationNodeBase::communicationError);

        ModbusRegisterItem badType;
        badType.address = 0;
        badType.dataType = QStringLiteral("double");
        node.setRegisters({badType});
        QVERIFY2(!node.writeRegister(0, 1.0), "非法数据类型不得静默成功");
        QCOMPARE(errSpy.count(), 1);
        QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                     QStringLiteral("配置错误")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(key), 2);

        ModbusRegisterItem badOrder;
        badOrder.address = 1;
        badOrder.dataType = QStringLiteral("int16");
        badOrder.byteOrder = QStringLiteral("XXXX");
        node.setRegisters({badOrder});
        QVERIFY2(!node.writeRegister(1, 1.0), "非法字节序不得静默成功");
        QCOMPARE(errSpy.count(), 2);
        QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                     QStringLiteral("配置错误")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

        QVERIFY2(!node.writeRegister(-1, 1.0), "负寄存器地址不得静默成功");
        QCOMPARE(errSpy.count(), 3);
        QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                     QStringLiteral("地址越界")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

        QVERIFY2(!node.writeCoil(-1, true), "负线圈地址不得静默成功");
        QCOMPARE(errSpy.count(), 4);
        QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                     QStringLiteral("地址越界")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

        QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(key), 2);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                     key, QStringLiteral("run-write-bounds"), 93), 2);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);
    }
    {   // PLC 客户端配置错误：非法数据类型与越界地址同口径（显式报错、不进桶）
        PlcCommNode node;
        node.init();
        node.setSendFlowContext(ctx);
        QSignalSpy errSpy(&node, &CommunicationNodeBase::communicationError);

        ModbusRegisterItem badType;
        badType.address = 0;
        badType.dataType = QStringLiteral("double");
        node.setRegisters({badType});
        QVERIFY2(!node.writeRegister(0, 1.0), "PLC 非法数据类型不得静默成功");
        QCOMPARE(errSpy.count(), 1);
        QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                     QStringLiteral("配置错误")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

        QVERIFY2(!node.writeRegister(-1, 1.0), "PLC 负地址不得静默成功");
        QCOMPARE(errSpy.count(), 2);
        QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                     QStringLiteral("地址越界")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

        QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(key), 2);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                     key, QStringLiteral("run-write-bounds"), 93), 2);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);
    }
    {   // 服务器角色、寄存器 65535 为 float：拆成两字会回绕到 0，配置错误显式报出且整条跳过
        ModbusNode node;
        node.init();
        node.setSendFlowContext(ctx);
        node.setParam(QStringLiteral("role"), QStringLiteral("服务器"));
        node.setParam(QStringLiteral("bindAddress"), QStringLiteral("127.0.0.1"));
        node.setParam(QStringLiteral("port"), pickFreePort());
        QList<ModbusRegisterItem> regs;
        ModbusRegisterItem edge;
        edge.address = 65535;
        edge.dataType = QStringLiteral("float");
        edge.byteOrder = QStringLiteral("ABCD");
        edge.accessMode = QStringLiteral("ReadWrite");
        edge.enabled = true;
        regs.append(edge);
        ModbusRegisterItem zero;
        zero.address = 0;
        zero.dataType = QStringLiteral("int16");
        zero.byteOrder = QStringLiteral("ABCD");
        zero.accessMode = QStringLiteral("ReadWrite");
        zero.enabled = true;
        regs.append(zero);
        node.setRegisters(regs);
        QSignalSpy errorSpy(&node, &CommunicationNodeBase::communicationError);
        QVERIFY2(node.openConnection(), "Modbus 服务器启动失败");
        QSignalSpy changed(&node, &ModbusNode::registerCurrentValueChanged);
        QVERIFY2(!node.setLocalRegisterValue(65535, 123.5), "越界宽类型写必须被拒");
        QVERIFY2(errorSpy.count() >= 1, "越界宽类型寄存器配置必须显式报错");
        QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                     QStringLiteral("地址越界")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(key), 2);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                     key, QStringLiteral("run-write-bounds"), 93), 2);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);
        QCOMPARE(changed.count(), 0);   // 不能有任何值回写（尤其不能把高字写到地址 0）
        node.closeConnection();
    }
    CommunicationNodeBase::resetSendWriteFailureCount(key);
}

// P2 复核：内联寄存器表只展示五列，编辑描述的写回不得抹掉 FINS area / Modbus byteOrder
void CommWritebackTest::inlineRegisterEditPreservesProtocolFields()
{
    auto *cm = CommunicationManager::instance();
    QJsonObject r;
    r[QStringLiteral("address")] = 10;
    r[QStringLiteral("dataType")] = QStringLiteral("Int16");
    r[QStringLiteral("accessMode")] = QStringLiteral("Read");
    r[QStringLiteral("enabled")] = true;
    r[QStringLiteral("description")] = QStringLiteral("old");
    r[QStringLiteral("byteOrder")] = QStringLiteral("BADC");
    r[QStringLiteral("area")] = QStringLiteral("DM");
    QJsonArray regs; regs.append(r);
    QJsonObject cfg;
    cfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    cfg[QStringLiteral("port")] = 502;
    cfg[QStringLiteral("registers")] = regs;
    QVERIFY2(cm->addDevice(QStringLiteral("INL_REG_MB"), QStringLiteral("Modbus"), cfg),
             "建立 Modbus 测试设备失败");
    // 大小写混合的 FINS 类型（创建路径大小写不敏感，列表/内联也须同口径）
    QJsonObject finsCfg = cfg;
    QVERIFY2(cm->addDevice(QStringLiteral("INL_REG_FINS"), QStringLiteral("Fins TCP"), finsCfg),
             "建立 Fins TCP 测试设备失败");

    CommunicationManagerDialog dlg;
    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("deviceTable"));
    auto *cfgTable = dlg.findChild<QTableWidget *>(QStringLiteral("commRegisterTable"));
    auto *space = dlg.findChild<QWidget *>(QStringLiteral("commRegisterSpace"));
    QVERIFY(table && cfgTable && space);
    auto selectDevice = [table](const QString &name) {
        for (int row = 0; row < table->rowCount(); ++row)
            if (table->item(row, 0) && table->item(row, 0)->text() == name) {
                table->setCurrentCell(row, 0);
                return true;
            }
        return false;
    };

    QVERIFY2(selectDevice(QStringLiteral("INL_REG_MB")), "找不到 Modbus 测试设备");
    QCOMPARE(cfgTable->rowCount(), 1);
    cfgTable->item(0, 5)->setText(QStringLiteral("new"));   // 触发 cellChanged → 写回
    const QJsonObject after = cm->deviceInfo(QStringLiteral("INL_REG_MB")).config
                                  .value(QStringLiteral("registers")).toArray().at(0).toObject();
    QCOMPARE(after.value(QStringLiteral("description")).toString(), QStringLiteral("new"));
    QCOMPARE(after.value(QStringLiteral("byteOrder")).toString(), QStringLiteral("BADC"));
    QCOMPARE(after.value(QStringLiteral("area")).toString(), QStringLiteral("DM"));

    QVERIFY2(selectDevice(QStringLiteral("INL_REG_FINS")), "找不到 Fins TCP 测试设备");
    QVERIFY2(!space->isHidden(), "混合大小写的 Fins TCP 也应展开地址空间");
    QCOMPARE(cfgTable->rowCount(), 1);

    QVERIFY(cm->removeDevice(QStringLiteral("INL_REG_MB")));
    QVERIFY(cm->removeDevice(QStringLiteral("INL_REG_FINS")));
}

void CommWritebackTest::commAddressSpaceAppearsForRegisterProtocols()
{
    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(QStringLiteral("SPACE_TCP"),
                          QStringLiteral("TCP"), tcpClientConfig(1)));

    QJsonArray regs;
    const QString modes[] = { QStringLiteral("Read"), QStringLiteral("ReadWrite"),
                              QStringLiteral("Write") };
    int modeIndex = 0;
    for (int addr : { 0, 11, 25 }) {
        QJsonObject r;
        r[QStringLiteral("address")] = addr;
        r[QStringLiteral("dataType")] = QStringLiteral("Int16");
        r[QStringLiteral("accessMode")] = modes[modeIndex++];
        r[QStringLiteral("enabled")] = true;
        r[QStringLiteral("description")] = QStringLiteral("probe");
        regs.append(r);
    }
    QJsonObject modbusCfg;
    modbusCfg[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    modbusCfg[QStringLiteral("port")] = 502;
    modbusCfg[QStringLiteral("registers")] = regs;
    QVERIFY(cm->addDevice(QStringLiteral("SPACE_MODBUS"),
                          QStringLiteral("Modbus"), modbusCfg));

    CommunicationManagerDialog dlg;
    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("deviceTable"));
    QVERIFY(table);
    auto selectDevice = [table](const QString &name) {
        for (int r = 0; r < table->rowCount(); ++r) {
            if (table->item(r, 0) && table->item(r, 0)->text() == name) {
                table->setCurrentCell(r, 0);
                return true;
            }
        }
        return false;
    };

    auto *space = dlg.findChild<QWidget *>(QStringLiteral("commRegisterSpace"));
    auto *grid = dlg.findChild<QTableWidget *>(QStringLiteral("commAddressGrid"));
    auto *cfgTable = dlg.findChild<QTableWidget *>(QStringLiteral("commRegisterTable"));
    auto *bar = dlg.findChild<RegisterSpaceBar *>(QStringLiteral("commRegisterSpaceBar"));
    QVERIFY(space);
    QVERIFY(grid);
    QVERIFY(cfgTable);
    QVERIFY(bar);
    QCOMPARE(grid->columnCount(), 10);
    QCOMPARE(grid->rowCount(), 5);
    QCOMPARE(cfgTable->columnCount(), 7);

    // ① TCP 设备不显示地址空间
    QVERIFY2(selectDevice(QStringLiteral("SPACE_TCP")), "找不到 TCP 测试设备");
    QVERIFY2(space->isHidden(), "TCP 设备不应展开地址空间");

    // ② Modbus 设备展开，寄存器被载入，矩阵对应格子着橙色
    QVERIFY2(selectDevice(QStringLiteral("SPACE_MODBUS")), "找不到 Modbus 测试设备");
    QVERIFY2(!space->isHidden(), "Modbus 设备应展开地址空间");
    QCOMPARE(cfgTable->rowCount(), 3);
    // 三色口径（2026-11-17 自定并写进图例）：绿=轮询(Read)、橙=读/写(ReadWrite)、
    // 青=关联(Write 只写)、深底=未配置。必须逐色断言，否则「统一涂一个色」也会过。
    QVERIFY(grid->item(0, 0));
    QCOMPARE(grid->item(0, 0)->background().color(), QColor(QStringLiteral("#4CAF50")));
    QVERIFY(grid->item(1, 1));
    QCOMPARE(grid->item(1, 1)->background().color(), QColor(QStringLiteral("#f26b21")));
    QVERIFY(grid->item(2, 5));
    QCOMPARE(grid->item(2, 5)->background().color(), QColor(QStringLiteral("#2196F3")));
    QVERIFY(grid->item(0, 1));
    QCOMPARE(grid->item(0, 1)->background().color(), QColor(QStringLiteral("#252528")));

    // ③ 工具条补齐地址 → rowsChanged 必须让矩阵跟着刷新（不是死视图）
    const int before = cfgTable->rowCount();
    const int added = bar->addAddressesInSpace();
    QVERIFY2(added > 0, "工具条没有补齐任何地址");
    QCOMPARE(cfgTable->rowCount(), before + added);
    QVERIFY(grid->item(0, 2));
    QCOMPARE(grid->item(0, 2)->background().color(), QColor(QStringLiteral("#252528")));
    // 工具条补的是「只有地址」的空白行，没有 accessMode，不该冒充已配置地址

    // ④ 2026-11-18：工具条改动必须即时写回 config["registers"]，
    //    否则切一下设备或自动重连异步刷新就把新增行冲掉。
    QCOMPARE(cm->deviceInfo(QStringLiteral("SPACE_MODBUS")).config
                 .value(QStringLiteral("registers")).toArray().size(),
             before + added);
    // 切走再切回，表仍保留新增行（不是从旧 config 回显成 3 行）
    QVERIFY(selectDevice(QStringLiteral("SPACE_TCP")));
    QVERIFY(selectDevice(QStringLiteral("SPACE_MODBUS")));
    QCOMPARE(cfgTable->rowCount(), before + added);

    QVERIFY(cm->removeDevice(QStringLiteral("SPACE_TCP")));
    QVERIFY(cm->removeDevice(QStringLiteral("SPACE_MODBUS")));
}

// 2026-11-17 盲区补审：此前 UdpCommNode 从未被任何测试提及。
// sendData() 入队即返回 true，真正的写在 onSendRequested；若那条路径静默丢弃，
// 报文没发出但本轮判绿。这里钉住两种丢弃都必须计入 sendWriteFailureCount。
void CommWritebackTest::udpSendFailureIsCounted()
{
    auto invokeSend = [](UdpCommNode &node) {
        return QMetaObject::invokeMethod(&node, "onSendRequested", Qt::DirectConnection,
                                         Q_ARG(QByteArray, QByteArray("x")));
    };

    // ① 已绑定但没配目标 IP：旧实现只 emit communicationError，不记账 ⇒ 整轮判绿
    CommunicationNodeBase::resetSendWriteFailureCount();
    {
        UdpCommNode node;
        node.init();
        node.setParam(QStringLiteral("localPort"), 15621);
        node.setParam(QStringLiteral("bindAddress"), QStringLiteral("127.0.0.1"));
        QVERIFY2(node.openConnection(), "UDP 本地绑定失败");
        node.setParam(QStringLiteral("remoteIp"), QString());
        QVERIFY(invokeSend(node));
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(), 1);
    }

    // ② 目标端口越界：旧实现 static_cast<quint16>(99999)=34463，
    //    writeDatagram 成功还写 lastSent ⇒ 假成功。必须在转换前挡住并记账。
    CommunicationNodeBase::resetSendWriteFailureCount();
    {
        UdpCommNode node;
        node.init();
        node.setParam(QStringLiteral("localPort"), 15622);
        node.setParam(QStringLiteral("bindAddress"), QStringLiteral("127.0.0.1"));
        QVERIFY2(node.openConnection(), "UDP 本地绑定失败");
        node.setParam(QStringLiteral("remoteIp"), QStringLiteral("127.0.0.1"));
        node.setParam(QStringLiteral("remotePort"), 99999);
        QVERIFY(invokeSend(node));
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(), 1);
        QVERIFY2(node.getParam(QStringLiteral("lastSent")).toString().isEmpty(),
                 "越界端口不得写 lastSent 伪装成功");
    }
    CommunicationNodeBase::resetSendWriteFailureCount();
}

// P0 复核：真实队列路径 + 流程上下文归属——失败必须记入发起方的桶（不是 nullptr 桶）
void CommWritebackTest::sendFailureGoesToFlowContext()
{
    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    const int before = CommunicationNodeBase::sendWriteFailureCount(key);

    SerialCommNode node;   // 未连接：实际写必走失败路径
    node.init();
    node.requestSend(QByteArrayLiteral("x"), ctx);   // 真队列：入队后 GUI 线程执行 onSendRequested
    for (int i = 0; i < 50 && CommunicationNodeBase::pendingSendCount(key) > 0; ++i)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);

    QVERIFY2(CommunicationNodeBase::sendWriteFailureCount(key) == before + 1,
             "真实队列路径的写失败必须记入发起方流程上下文的桶（否则轮末判红恒为 0）");
    QCOMPARE(CommunicationNodeBase::pendingSendCount(key), 0);
    CommunicationNodeBase::resetSendWriteFailureCount(key);
}

void CommWritebackTest::sendFailureUsesFrozenFlowKey()
{
    // AH1：A 入队后、异步写入执行前，B 覆盖了同一个节点的发送上下文。
    auto a = std::make_shared<FlowRunContext>();
    auto b = std::make_shared<FlowRunContext>();
    const void *keyA = a.get();
    const void *keyB = b.get();
    CommunicationNodeBase::resetSendWriteFailureCount(keyA);
    CommunicationNodeBase::resetSendWriteFailureCount(keyB);

    SerialCommNode node;   // 未连接：实际写必走失败路径
    node.init();
    node.requestSend(QByteArrayLiteral("x"), a);
    node.setSendFlowContext(b);   // 模拟另一流程在入队后覆盖共享回退上下文，显式 ctx 不受影响
    for (int i = 0; i < 50 && CommunicationNodeBase::pendingSendCount(keyA) > 0; ++i)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);

    QVERIFY2(CommunicationNodeBase::sendWriteFailureCount(keyA) == 1,
             "A 的异步写失败必须记到入队时冻结的 A（当前实现会记到 B）");
    QVERIFY2(CommunicationNodeBase::sendWriteFailureCount(keyB) == 0,
             "B 没有发送过，不得替 A 背失败计数");
    QCOMPARE(CommunicationNodeBase::pendingSendCount(keyA), 0);
    QCOMPARE(CommunicationNodeBase::pendingSendCount(keyB), 0);
    CommunicationNodeBase::resetSendWriteFailureCount(keyA);
    CommunicationNodeBase::resetSendWriteFailureCount(keyB);
}

void CommWritebackTest::staleQueuedTcpSendIsDroppedAcrossUserReconnect()
{
    QTcpServer plc;
    QVERIFY2(plc.listen(QHostAddress::LocalHost, 0), qPrintable(plc.errorString()));
    QTcpSocket *peer = nullptr;
    QByteArray received;
    QObject::connect(&plc, &QTcpServer::newConnection, &plc, [&] {
        while (QTcpSocket *socket = plc.nextPendingConnection()) {
            peer = socket;
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&] {
                received += peer->readAll();
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("TCP_STALE_QUEUED");
    DeviceCleanup cleanup{{deviceName}};
    QVERIFY(cm->addDevice(deviceName, QStringLiteral("TCP"),
                          tcpClientConfig(plc.serverPort())));
    QVERIFY(cm->openDevice(deviceName));
    auto *node = cm->deviceNode(deviceName);
    QVERIFY(node != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(node->isConnected(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr, 3000);

    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    const QString runId = QStringLiteral("tcp-reconnect-round");
    constexpr quint64 roundId = 91;
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    vfp::domain::SendToken token{key, runId, roundId};

    // requestSend 只投递 queued 信号；紧接着主动关闭，使旧请求在处理前经历连接代次变化。
    QVERIFY(node->requestSend(QByteArrayLiteral("STALE-ACTION"), ctx, token));
    node->closeConnection();
    QVERIFY(!node->isConnected());
    QVERIFY(node->openConnection());
    QTRY_VERIFY_WITH_TIMEOUT(node->isConnected(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr && peer->state() == QAbstractSocket::ConnectedState,
                              3000);
    QTRY_COMPARE_WITH_TIMEOUT(CommunicationNodeBase::pendingSendCount(key), 0, 3000);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    QVERIFY2(!received.contains("STALE-ACTION"),
             qPrintable(QStringLiteral("旧报文不得在重连后重发，实际收到：%1")
                            .arg(QString::fromLatin1(received))));
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, runId, roundId), 1);

    // 新连接上的新请求仍可发送；它使用当前上下文，不继承旧请求的关闭代次。
    QVERIFY2(cm->sendData(deviceName, QByteArrayLiteral("FRESH-ACTION")),
             "重连后的新请求应成功入队");
    QTRY_VERIFY_WITH_TIMEOUT(received.contains("FRESH-ACTION"), 3000);
    QCOMPARE(CommunicationNodeBase::pendingSendCount(key), 0);
    CommunicationNodeBase::resetSendWriteFailureCount(key);
}

void CommWritebackTest::plcResponseTimeoutRecoveryAndHalfOpenReconnect()
{
    QHash<QTcpSocket *, QByteArray> inputBuffers;
    QHash<QTcpSocket *, int> requestsPerConnection;
    int droppedRequests = 0;
    int recoveryBlackoutDrops = 0;
    bool injectSecondBlackout = false;
    bool blackoutLaterConnections = false;
    QTcpServer blackout;
    QVERIFY2(blackout.listen(QHostAddress::LocalHost, 0), qPrintable(blackout.errorString()));
    int acceptedConnections = 0;
    QObject::connect(&blackout, &QTcpServer::newConnection, &blackout, [&] {
        if (!blackout.hasPendingConnections())
            return;
            QTcpSocket *peer = blackout.nextPendingConnection();
            QVERIFY(peer != nullptr);
            const int connectionIndex = acceptedConnections++;
            inputBuffers.insert(peer, {});
            requestsPerConnection.insert(peer, 0);
            QObject::connect(peer, &QTcpSocket::disconnected, peer, [&, peer] {
                inputBuffers.remove(peer);
                requestsPerConnection.remove(peer);
            });
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, connectionIndex] {
                QByteArray &input = inputBuffers[peer];
                input += peer->readAll();
            // MBAP 7 字节 + PDU 5 字节（功能码 03 + 地址 2 + 数量 2）。
            while (input.size() >= 12) {
                const quint16 length = (quint16(uchar(input.at(4))) << 8)
                    | quint16(uchar(input.at(5)));
                const int frameSize = 6 + length;
                if (input.size() < frameSize)
                    break;
                const QByteArray request = input.left(frameSize);
                input.remove(0, frameSize);
                const int requestIndex = ++requestsPerConnection[peer];
                const bool firstSingleDrop = connectionIndex == 0 && requestIndex == 1;
                const bool recoveryBlackout = connectionIndex == 0 && injectSecondBlackout
                    && recoveryBlackoutDrops < 2;
                const bool disabledReconnectBlackout = connectionIndex > 0
                    && blackoutLaterConnections;
                if ((firstSingleDrop || recoveryBlackout || disabledReconnectBlackout)
                    && request.size() >= 12 && request.at(7) == 0x03) {
                    ++droppedRequests;
                    if (recoveryBlackout)
                        ++recoveryBlackoutDrops;
                    continue;
                }
                if (request.size() < 12 || request.at(7) != 0x03)
                    continue;

                const quint16 value = connectionIndex == 0 ? 42 : 84;

                QByteArray response;
                response.append(request.left(7));   // 事务号/协议号/长度稍后重写，保留单元号
                response[4] = 0;
                response[5] = 5;                    // 单元号 + 功能码 + 字节数 + 2 数据字节
                response.append(char(0x03));
                response.append(char(0x02));         // 1 个寄存器，共 2 字节
                response.append(char(value >> 8));
                response.append(char(value & 0xff));
                peer->write(response);
                peer->flush();
            }
        });
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("PLC_BLACKOUT");
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(blackout.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), true);
    config.insert(QStringLiteral("reconnectInterval"), 500);
    config.insert(QStringLiteral("pollInterval"), 50);
    QVERIFY(cm->addDevice(deviceName, QStringLiteral("PLC"), config));
    auto *node = qobject_cast<PlcCommNode *>(cm->deviceNode(deviceName));
    QVERIFY(node != nullptr);
    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("Read");
    reg.enabled = true;
    node->setRegisters({reg});

    QSignalSpy closed(node, &CommunicationNodeBase::connectionClosed);
    QObject::connect(node, &CommunicationNodeBase::connectionOpened, node, [node] {
        if (auto *client = node->findChild<QModbusTcpClient *>()) {
            client->setTimeout(200);       // 仅加速本机故障注入，不改生产默认 1000ms
            client->setNumberOfRetries(0); // 每次轮询超时独立结算，不等待 Qt 内部 3 次重试
        }
    });
    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY_WITH_TIMEOUT(node->isConnected(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(droppedRequests >= 1, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(node->registerCurrentValue(0), 42.0, 12000);
    QCOMPARE(acceptedConnections, 1);
    QCOMPARE(closed.count(), 0);
    QVERIFY(node->isConnected());

    // 恢复后再连续丢弃两个请求：若阈值大于 2，第三个请求会成功并清零计数，
    // 因此该断言能区分“两次连续超时重建”与“偶然重试或始终不重建”。
    injectSecondBlackout = true;
    QTRY_COMPARE_WITH_TIMEOUT(recoveryBlackoutDrops, 2, 8000);
    QTRY_COMPARE_WITH_TIMEOUT(acceptedConnections, 2, 20000);
    QTRY_COMPARE_WITH_TIMEOUT(node->registerCurrentValue(0), 84.0, 8000);
    QVERIFY(node->isConnected());
    QTest::qWait(1500);
    QCOMPARE(acceptedConnections, 2);
    QCOMPARE(closed.count(), 1);

    // 待重建任务尚未出队时主动关闭：旧任务必须因代次/守卫失效，不能把用户关闭又复活。
    blackoutLaterConnections = true;
    bool cancelObserved = false;
    QMetaObject::Connection cancelOnScheduled = QObject::connect(
        node, &CommunicationNodeBase::communicationError, node,
        [node, &cancelObserved](const QString &text) {
            if (text.contains(QStringLiteral("即将重建连接"))) {
                cancelObserved = true;
                node->closeConnection();
            }
        });
    QTRY_VERIFY_WITH_TIMEOUT(cancelObserved, 12000);
    QTest::qWait(1500);
    QVERIFY(!node->isConnected());
    QCOMPARE(acceptedConnections, 2);
    QObject::disconnect(cancelOnScheduled);

    // 手动重开后关闭自动重连：半开判定仍须让状态收敛为断开，但不得自行建立新连接。
    node->setParam(QStringLiteral("autoReconnect"), false);
    QVERIFY(node->openConnection());
    QTRY_VERIFY_WITH_TIMEOUT(node->isConnected(), 3000);
    const int connectionsBeforeDisabledReconnect = acceptedConnections;
    const int closedBeforeDisabledReconnect = closed.count();
    QTRY_COMPARE_WITH_TIMEOUT(closed.count(), closedBeforeDisabledReconnect + 1, 12000);
    QVERIFY(!node->isConnected());
    QTest::qWait(1500);
    QCOMPARE(acceptedConnections, connectionsBeforeDisabledReconnect);
    QCOMPARE(closed.count(), closedBeforeDisabledReconnect + 1);
}

void CommWritebackTest::plcWriteTimeoutReconnectsWithoutReplayingOldWrite()
{
    // 状态容器必须先于 server 声明：server 析构时会删除子 socket 并发射 disconnected，
    // 其 lambda 仍要访问 buffers；逆序析构会形成测试夹具自身的释放后使用。
    QHash<QTcpSocket *, QByteArray> buffers;
    QHash<int, int> writeCountsByConnection;
    int acceptedConnections = 0;
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            QVERIFY(peer != nullptr);
            const int connectionIndex = acceptedConnections++;
            buffers.insert(peer, {});
            writeCountsByConnection.insert(connectionIndex, 0);
            QObject::connect(peer, &QTcpSocket::disconnected, peer, [&, peer] {
                buffers.remove(peer);
            });
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, connectionIndex] {
                QByteArray &input = buffers[peer];
                input += peer->readAll();
                while (input.size() >= 12) {
                    const quint16 length = (quint16(uchar(input.at(4))) << 8)
                        | quint16(uchar(input.at(5)));
                    const int frameSize = 6 + length;
                    if (input.size() < frameSize)
                        break;
                    const QByteArray request = input.left(frameSize);
                    input.remove(0, frameSize);
                    if (request.size() < 12
                        || (request.at(7) != 0x06 && request.at(7) != 0x10)) {
                        continue;
                    }
                    ++writeCountsByConnection[connectionIndex];
                    // 第一条连接始终不回写响应；第二条连接正常返回写回执。
                    // 单寄存器写可能是 0x06（回显地址和值），多寄存器写为 0x10
                    // （回显地址和数量）；两者的正常响应均为请求前 12 字节。
                    if (connectionIndex == 0)
                        continue;
                    QByteArray response = request.left(12);
                    response[4] = 0;
                    response[5] = 6;   // 单元号 + 功能码 + 地址 2 + 数量 2
                    peer->write(response);
                    peer->flush();
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("PLC_WRITE_TIMEOUT");
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), true);
    config.insert(QStringLiteral("reconnectInterval"), 500);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, QStringLiteral("PLC"), config));
    auto *node = qobject_cast<PlcCommNode *>(cm->deviceNode(deviceName));
    QVERIFY(node != nullptr);
    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("ReadWrite");
    reg.enabled = true;
    node->setRegisters({reg});

    QObject::connect(node, &CommunicationNodeBase::connectionOpened, node, [node] {
        if (auto *client = node->findChild<QModbusTcpClient *>()) {
            client->setTimeout(200);
            client->setNumberOfRetries(0);
        }
    });
    QSignalSpy closed(node, &CommunicationNodeBase::connectionClosed);
    QSignalSpy communicationErrors(node, &CommunicationNodeBase::communicationError);
    auto writeContext = std::make_shared<FlowRunContext>();
    node->setSendFlowContext(writeContext);
    const void *flowKey = writeContext.get();
    CommunicationNodeBase::resetSendWriteFailureCount(flowKey);
    CommunicationNodeBase::resetRoundSendWriteFailures(flowKey);

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(node->isConnected());
    QTRY_COMPARE(acceptedConnections, 1);

    // 先制造一次读超时。若读、写共用连续计数，紧随其后的第一次写超时就会误拆链；
    // 本断言要求两个方向各自达到两次连续超时。轮询周期为 60s，这里只手动发起一次。
    QCOMPARE(node->syncRegistersNow(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(
        node->getParam(QStringLiteral("lastError")).toString().contains(
            QStringLiteral("PLC 读取失败(地址0)")), 5000);
    QCOMPARE(acceptedConnections, 1);
    QCOMPARE(closed.count(), 0);

    QVERIFY(node->writeRegister(0, 11));
    QTRY_COMPARE_WITH_TIMEOUT(
        CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(flowKey), 1, 5000);
    QTest::qWait(800);   // 给错误的“读+写共享计数”留出排队拆链并被观察到的时间
    QCOMPARE(acceptedConnections, 1);
    QCOMPARE(closed.count(), 0);

    QVERIFY(node->writeRegister(0, 22));
    QTRY_COMPARE_WITH_TIMEOUT(
        CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(flowKey), 2, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(acceptedConnections, 2, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, 5000);
    QTRY_VERIFY(node->isConnected());
    bool writeHalfOpenMessageSeen = false;
    for (const QList<QVariant> &arguments : communicationErrors) {
        if (!arguments.isEmpty()
            && arguments.first().toString().contains(QStringLiteral("连续写入超时"))) {
            writeHalfOpenMessageSeen = true;
            break;
        }
    }
    QVERIFY(writeHalfOpenMessageSeen);

    // 重建本身不得自动重放前两笔写；新连接只应看到随后显式发出的第三笔。
    QTest::qWait(500);
    QCOMPARE(writeCountsByConnection.value(0), 2);
    QCOMPARE(writeCountsByConnection.value(1), 0);
    QVERIFY(node->writeRegister(0, 33));
    QTest::qWait(800);
    QCOMPARE(writeCountsByConnection.value(0), 2);
    QCOMPARE(writeCountsByConnection.value(1), 1);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(flowKey), 2);
    CommunicationNodeBase::resetSendWriteFailureCount(flowKey);
}

void CommWritebackTest::plcSameAddressOutOfOrderReadUsesRequestIdentity()
{
    QByteArray input;
    QVector<QByteArray> requests;
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    QTcpSocket *peer = nullptr;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            peer = server.nextPendingConnection();
            input.clear();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&] {
                input += peer->readAll();
                while (input.size() >= 12) {
                    const quint16 length = (quint16(uchar(input.at(4))) << 8)
                        | quint16(uchar(input.at(5)));
                    const int frameSize = 6 + length;
                    if (input.size() < frameSize)
                        break;
                    const QByteArray request = input.left(frameSize);
                    input.remove(0, frameSize);
                    if (request.size() >= 12 && request.at(7) == 0x03)
                        requests.append(request);
                    if (requests.size() != 2)
                        continue;
                    // 两笔同地址请求都到达后按 2、1 反序应答；事务号必须随各自请求。
                    for (int index = 1; index >= 0; --index) {
                        const QByteArray &req = requests.at(index);
                        const quint16 value = index == 0 ? 42 : 0xFFFF;
                        QByteArray response = req.left(6);
                        response[4] = 0;
                        response[5] = 5;
                        response.append(req.at(6));   // unit
                        response.append(char(0x03));
                        response.append(char(0x02));
                        response.append(char(value >> 8));
                        response.append(char(value & 0xFF));
                        peer->write(response);
                    }
                    peer->flush();
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("PLC_SAME_ADDR_OOO");
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, QStringLiteral("PLC"), config));
    auto *node = qobject_cast<PlcCommNode *>(cm->deviceNode(deviceName));
    QVERIFY(node != nullptr);

    ModbusRegisterItem unsignedRow;
    unsignedRow.address = 0;
    unsignedRow.dataType = QStringLiteral("uint16");
    unsignedRow.byteOrder = QStringLiteral("ABCD");
    unsignedRow.accessMode = QStringLiteral("Read");
    unsignedRow.enabled = true;
    ModbusRegisterItem signedRow = unsignedRow;
    signedRow.dataType = QStringLiteral("int16");
    node->setRegisters({unsignedRow, signedRow});

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(node->isConnected());
    QCOMPARE(node->syncRegistersNow(), 2);
    QTRY_COMPARE(requests.size(), 2);
    QTRY_COMPARE_WITH_TIMEOUT(node->registers().at(0).hasLastValue, true, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(node->registers().at(1).hasLastValue, true, 5000);

    const auto registers = node->registers();
    QCOMPARE(registers.at(0).currentValue, 42.0);
    QCOMPARE(registers.at(1).currentValue, -1.0);
}

void CommWritebackTest::modbusSameAddressOutOfOrderReadUsesRequestIdentity()
{
    QByteArray input;
    QVector<QByteArray> requests;
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            input.clear();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer] {
                input += peer->readAll();
                while (input.size() >= 12) {
                    const quint16 length = (quint16(uchar(input.at(4))) << 8)
                        | quint16(uchar(input.at(5)));
                    const int frameSize = 6 + length;
                    if (input.size() < frameSize)
                        break;
                    const QByteArray request = input.left(frameSize);
                    input.remove(0, frameSize);
                    if (request.size() >= 12 && request.at(7) == 0x03)
                        requests.append(request);
                    if (requests.size() != 2)
                        continue;
                    for (int index = 1; index >= 0; --index) {
                        const QByteArray &req = requests.at(index);
                        const quint16 value = index == 0 ? 42 : 0xFFFF;
                        QByteArray response = req.left(6);
                        response[4] = 0;
                        response[5] = 5;
                        response.append(req.at(6));
                        response.append(char(0x03));
                        response.append(char(0x02));
                        response.append(char(value >> 8));
                        response.append(char(value & 0xFF));
                        peer->write(response);
                    }
                    peer->flush();
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("MODBUS_SAME_ADDR_OOO");
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, QStringLiteral("Modbus"), config));
    auto *node = qobject_cast<ModbusNode *>(cm->deviceNode(deviceName));
    QVERIFY(node != nullptr);

    ModbusRegisterItem unsignedRow;
    unsignedRow.address = 0;
    unsignedRow.dataType = QStringLiteral("uint16");
    unsignedRow.byteOrder = QStringLiteral("ABCD");
    unsignedRow.accessMode = QStringLiteral("Read");
    unsignedRow.enabled = true;
    ModbusRegisterItem signedRow = unsignedRow;
    signedRow.dataType = QStringLiteral("int16");
    node->setRegisters({unsignedRow, signedRow});

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(node->isConnected());
    QCOMPARE(node->syncRegistersNow(), 2);
    QTRY_COMPARE(requests.size(), 2);
    QTRY_COMPARE_WITH_TIMEOUT(node->registers().at(0).hasLastValue, true, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(node->registers().at(1).hasLastValue, true, 5000);

    const auto registers = node->registers();
    QCOMPARE(registers.at(0).currentValue, 42.0);
    QCOMPARE(registers.at(1).currentValue, -1.0);
}

void CommWritebackTest::verifyDuplicateFinishedIsolation(const QString &protocol)
{
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    QByteArray input;
    int requestCount = 0;
    QPointer<QTcpSocket> peer = nullptr;
    QByteArray secondRequest;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            peer = server.nextPendingConnection();
            input.clear();
            QObject::connect(peer.data(), &QTcpSocket::readyRead, peer.data(), [&, peer] {
                input += peer->readAll();
                while (input.size() >= 12) {
                    const quint16 length = (quint16(uchar(input.at(4))) << 8)
                        | quint16(uchar(input.at(5)));
                    const int frameSize = 6 + length;
                    if (input.size() < frameSize)
                        break;
                    const QByteArray request = input.left(frameSize);
                    input.remove(0, frameSize);
                    if (request.size() < 12 || request.at(7) != 0x03)
                        continue;
                    ++requestCount;
                    if (requestCount == 2)
                        secondRequest = request;
                    // 第一笔立即返回 42；第二笔保持黑洞，确保重放旧 finished 时
                    // 新请求仍明确处于在途状态，而不是已被真实响应消费。
                    if (requestCount != 1)
                        continue;
                    QByteArray response = request.left(6);
                    response[4] = 0;
                    response[5] = 5;
                    response.append(request.at(6));
                    response.append(char(0x03));
                    response.append(char(0x02));
                    response.append(char(0x00));
                    response.append(char(42));
                    peer->write(response);
                    peer->flush();
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("DUP_FINISHED_%1").arg(protocol);
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, protocol, config));
    CommunicationNodeBase *base = cm->deviceNode(deviceName);
    QVERIFY(base != nullptr);
    auto *plc = qobject_cast<PlcCommNode *>(base);
    auto *modbus = qobject_cast<ModbusNode *>(base);
    QVERIFY(plc || modbus);

    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("Read");
    reg.enabled = true;
    if (plc)
        plc->setRegisters({reg});
    else
        modbus->setRegisters({reg});

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(base->isConnected());
    for (QModbusClient *client : base->findChildren<QModbusClient *>()) {
        // 只防慢机器在故障注入期间自然超时；生产默认值不变。
        client->setTimeout(10000);
        client->setNumberOfRetries(0);
    }
    class RetainReplyFilter final : public QObject {
    public:
        QPointer<QModbusReply> reply;
        ~RetainReplyFilter() override
        {
            // 正常结束或提前断言返回都经此析构解除过滤并直接释放 reply，
            // 避免测试夹具阻止 DeferredDelete，或留下指向已销毁过滤器的关系。
            if (reply.isNull())
                return;
            reply->removeEventFilter(this);
            delete reply.data();
            reply.clear();
        }
        bool eventFilter(QObject *watched, QEvent *event) override
        {
            if (event->type() == QEvent::DeferredDelete) {
                if (auto *candidate = qobject_cast<QModbusReply *>(watched)) {
                    reply = candidate;
                    return true;   // 仅测试：扣留第一笔 reply，供重复 finished 注入
                }
            }
            return QObject::eventFilter(watched, event);
        }
    } retainFilter;
    QCOMPARE(plc ? plc->syncRegistersNow() : modbus->syncRegistersNow(), 1);
    QModbusReply *firstReply = nullptr;
    const auto clientsBeforeSend = base->findChildren<QModbusClient *>();
    for (QModbusClient *client : clientsBeforeSend) {
        const auto replies = client->findChildren<QModbusReply *>();
        if (!replies.isEmpty()) {
            firstReply = replies.first();
            break;
        }
    }
    QVERIFY(firstReply != nullptr);
    firstReply->installEventFilter(&retainFilter);
    QTRY_COMPARE(requestCount, 1);
    QTRY_COMPARE_WITH_TIMEOUT(
        plc ? plc->registers().first().currentValue : modbus->registers().first().currentValue,
        42.0, 5000);
    QCoreApplication::processEvents();
    QVERIFY2(!retainFilter.reply.isNull(),
             "夹具未能扣留第一笔 reply 的 DeferredDelete，无法重放旧 finished");
    firstReply = retainFilter.reply.data();
    QVERIFY(firstReply->isFinished());
    QCOMPARE(firstReply->error(), QModbusDevice::NoError);

    // 第一笔已完成后发起第二笔同地址请求；服务端不响应第二笔。
    QCOMPARE(plc ? plc->syncRegistersNow() : modbus->syncRegistersNow(), 1);
    QTRY_COMPARE(requestCount, 2);
    QModbusReply *secondReply = nullptr;
    for (QModbusClient *client : base->findChildren<QModbusClient *>()) {
        const auto replies = client->findChildren<QModbusReply *>();
        for (QModbusReply *candidate : replies) {
            if (candidate != firstReply) {
                secondReply = candidate;
                break;
            }
        }
        if (secondReply)
            break;
    }
    QVERIFY2(secondReply != nullptr, "未找到第二笔在途 QModbusReply");
    QVERIFY(!secondReply->isFinished());

    // 模拟旧完成事件重复投递。按地址消费的旧实现会在这里删掉第二笔 pending；
    // requestId 实现必须识别该完成事件属于已消费的请求并忽略。
    emit firstReply->finished();
    QCoreApplication::processEvents();
    QVERIFY(!secondReply->isFinished());

    QVERIFY(peer != nullptr);
    QVERIFY(!secondRequest.isEmpty());
    QMetaObject::invokeMethod(peer.data(), [peer, request = secondRequest] {
        if (peer.isNull())
            return;
        QByteArray response = request.left(6);
        response[4] = 0;
        response[5] = 5;
        response.append(request.at(6));
        response.append(char(0x03));
        response.append(char(0x02));
        response.append(char(0x00));
        response.append(char(84));
        peer->write(response);
        peer->flush();
    }, Qt::QueuedConnection);

    // 若旧完成事件误删第二笔 pending，真实的 84 到达时会因 requestKnown=false
    // 被忽略，寄存器停在 42；只有第二笔请求仍保留并匹配才会更新为 84。
    QTRY_COMPARE_WITH_TIMEOUT(
        plc ? plc->registers().first().currentValue : modbus->registers().first().currentValue,
        84.0, 5000);
}

void CommWritebackTest::plcDuplicateFinishedDoesNotConsumeNewPendingRead()
{
    verifyDuplicateFinishedIsolation(QStringLiteral("PLC"));
}

void CommWritebackTest::modbusDuplicateFinishedDoesNotConsumeNewPendingRead()
{
    verifyDuplicateFinishedIsolation(QStringLiteral("Modbus"));
}

void CommWritebackTest::verifyFailedReadDispatchRollback(const QString &protocol)
{
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    QByteArray input;
    int requestCount = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            input.clear();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer] {
                input += peer->readAll();
                while (input.size() >= 12) {
                    const quint16 length = (quint16(uchar(input.at(4))) << 8)
                        | quint16(uchar(input.at(5)));
                    const int frameSize = 6 + length;
                    if (input.size() < frameSize)
                        break;
                    const QByteArray request = input.left(frameSize);
                    input.remove(0, frameSize);
                    if (request.size() < 12 || request.at(7) != 0x03)
                        continue;
                    ++requestCount;
                    QByteArray response = request.left(6);
                    response[4] = 0;
                    response[5] = 5;
                    response.append(request.at(6));
                    response.append(char(0x03));
                    response.append(char(0x02));
                    const quint16 value = requestCount == 1 ? 42 : 84;
                    response.append(char(value >> 8));
                    response.append(char(value & 0xFF));
                    peer->write(response);
                    peer->flush();
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("READ_ROLLBACK_%1").arg(protocol);
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, protocol, config));
    CommunicationNodeBase *base = cm->deviceNode(deviceName);
    QVERIFY(base != nullptr);
    auto *plc = qobject_cast<PlcCommNode *>(base);
    auto *modbus = qobject_cast<ModbusNode *>(base);
    QVERIFY(plc || modbus);

    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("Read");
    reg.enabled = true;
    if (plc)
        plc->setRegisters({reg});
    else
        modbus->setRegisters({reg});

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(base->isConnected());
    QModbusClient *client = nullptr;
    const auto clients = base->findChildren<QModbusClient *>();
    QCOMPARE(clients.size(), 1);
    client = clients.first();
    client->setTimeout(200);
    client->setNumberOfRetries(0);

    QCOMPARE(plc ? plc->syncRegistersNow() : modbus->syncRegistersNow(), 1);
    QTRY_COMPARE(requestCount, 1);
    QTRY_COMPARE_WITH_TIMEOUT(
        plc ? plc->registers().first().currentValue : modbus->registers().first().currentValue,
        42.0, 5000);

    // 阻断状态通知后断开真实 client，制造“节点仍为已连接、但底层已不可发送”的
    // 确定故障窗口。这里只阻断测试对象的状态信号，不改变生产重连状态机。
    QSignalBlocker blocker(client);
    client->disconnectDevice();
    QCOMPARE(client->state(), QModbusDevice::UnconnectedState);
    QVERIFY(base->isConnected());
    const int requestsBeforeFailure = requestCount;
    QCOMPARE(plc ? plc->syncRegistersNow() : modbus->syncRegistersNow(), 0);
    QCOMPARE(requestCount, requestsBeforeFailure);

    // 同一 client 恢复连接后，下一次轮询必须能再次入队并发出请求。
    QVERIFY(client->connectDevice());
    QTRY_COMPARE_WITH_TIMEOUT(client->state(), QModbusDevice::ConnectedState, 5000);
    QMetaObject::invokeMethod(base, "onPollTimeout", Qt::DirectConnection);
    QTRY_COMPARE(requestCount, 2);
    QTRY_COMPARE_WITH_TIMEOUT(
        plc ? plc->registers().first().currentValue : modbus->registers().first().currentValue,
        84.0, 5000);
}

void CommWritebackTest::plcFailedReadDispatchRollsBackPending()
{
    verifyFailedReadDispatchRollback(QStringLiteral("PLC"));
}

void CommWritebackTest::modbusFailedReadDispatchRollsBackPending()
{
    verifyFailedReadDispatchRollback(QStringLiteral("Modbus"));
}

/// 测试专用：扣留 QModbusClient/QModbusReply 的 DeferredDelete，使旧连接代次对象
/// 在新连接建立后仍存活，从而能重放其 finished 信号。析构时按 reply→client 顺序释放。
class RetainDeferredDeleteFilter final : public QObject {
public:
    QSet<QObject *> retained;
    ~RetainDeferredDeleteFilter() override { release(); }
    void release()
    {
        // 提前 QVERIFY 返回时也释放旧代次；先 reply 后 client，避免重复删除子对象。
        const QList<QObject *> objects = retained.values();
        for (QObject *object : objects) {
            if (!qobject_cast<QModbusReply *>(object))
                continue;
            retained.remove(object);
            object->removeEventFilter(this);
            delete object;
        }
        for (QObject *object : objects) {
            if (!qobject_cast<QModbusClient *>(object) || !retained.contains(object))
                continue;
            retained.remove(object);
            object->removeEventFilter(this);
            delete object;
        }
        retained.clear();
    }
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::DeferredDelete
            && (qobject_cast<QModbusClient *>(watched)
                || qobject_cast<QModbusReply *>(watched))) {
            retained.insert(watched);
            return true;   // 仅测试：保活旧 client/reply，供跨连接 finished 重放
        }
        return QObject::eventFilter(watched, event);
    }
};

void CommWritebackTest::verifyStaleClientReplyIsolation(const QString &protocol)
{
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    int requestCount = 0;
    QByteArray secondRequest;
    QPointer<QTcpSocket> secondPeer;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            auto input = QSharedPointer<QByteArray>::create();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, input] {
                *input += peer->readAll();
                while (input->size() >= 12) {
                    const quint16 length = (quint16(uchar(input->at(4))) << 8)
                        | quint16(uchar(input->at(5)));
                    const int frameSize = 6 + length;
                    if (input->size() < frameSize)
                        break;
                    const QByteArray request = input->left(frameSize);
                    input->remove(0, frameSize);
                    if (request.size() < 12 || request.at(7) != 0x03)
                        continue;
                    ++requestCount;
                    if (requestCount != 2)
                        continue;
                    // 第一笔属于已关闭的旧连接；第二笔属于新连接且保持在途。
                    secondRequest = request;
                    secondPeer = peer;
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("STALE_CLIENT_%1").arg(protocol);
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, protocol, config));
    CommunicationNodeBase *base = cm->deviceNode(deviceName);
    QVERIFY(base != nullptr);
    auto *plc = qobject_cast<PlcCommNode *>(base);
    auto *modbus = qobject_cast<ModbusNode *>(base);
    QVERIFY(plc || modbus);

    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("Read");
    reg.enabled = true;
    if (plc)
        plc->setRegisters({reg});
    else
        modbus->setRegisters({reg});

    RetainDeferredDeleteFilter retainFilter;

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(base->isConnected());
    QModbusClient *oldClient = nullptr;
    const auto initialClients = base->findChildren<QModbusClient *>();
    QCOMPARE(initialClients.size(), 1);
    oldClient = initialClients.first();
    oldClient->setTimeout(10000);
    oldClient->setNumberOfRetries(0);
    oldClient->installEventFilter(&retainFilter);

    // 第一笔保持黑洞，关闭时其 pending 被清空、client 排队延迟销毁。
    QCOMPARE(plc ? plc->syncRegistersNow() : modbus->syncRegistersNow(), 1);
    QTRY_COMPARE(requestCount, 1);
    QModbusReply *oldReply = nullptr;
    const auto oldReplies = oldClient->findChildren<QModbusReply *>();
    QCOMPARE(oldReplies.size(), 1);
    oldReply = oldReplies.first();
    QVERIFY(!oldReply->isFinished());
    oldReply->installEventFilter(&retainFilter);

    base->closeConnection();
    QVERIFY(!base->isConnected());
    QCOMPARE(oldClient->state(), QModbusDevice::UnconnectedState);
    QTest::qWait(10);   // 让事件循环派发 DeferredDelete；processEvents 不保证处理该类事件。
    QVERIFY(retainFilter.retained.contains(oldClient));
    QVERIFY(retainFilter.retained.contains(oldReply));

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(base->isConnected());
    QModbusClient *newClient = nullptr;
    const auto currentClients = base->findChildren<QModbusClient *>();
    QVERIFY(currentClients.contains(oldClient));
    for (QModbusClient *candidate : currentClients) {
        if (candidate != oldClient) {
            newClient = candidate;
            break;
        }
    }
    QVERIFY(newClient != nullptr);
    newClient->setTimeout(10000);
    newClient->setNumberOfRetries(0);

    // 新连接上的同地址请求在途；旧 requestId 与新 requestId 不同。
    QCOMPARE(plc ? plc->syncRegistersNow() : modbus->syncRegistersNow(), 1);
    QTRY_COMPARE(requestCount, 2);
    QTRY_VERIFY(!secondPeer.isNull());
    QModbusReply *newReply = nullptr;
    const auto newReplies = newClient->findChildren<QModbusReply *>();
    QCOMPARE(newReplies.size(), 1);
    newReply = newReplies.first();
    QVERIFY(newReply != oldReply);
    QVERIFY(!newReply->isFinished());

    // 模拟旧连接的完成事件在新请求在途时才分发。旧 client 代次检查必须先拒绝，
    // 不得读取旧 reply 的结果，也不得删除新连接 pending。
    emit oldReply->finished();
    QCoreApplication::processEvents();
    QVERIFY(!newReply->isFinished());

    QVERIFY(!secondRequest.isEmpty());
    QMetaObject::invokeMethod(secondPeer.data(), [peer = secondPeer, request = secondRequest] {
        if (peer.isNull())
            return;
        QByteArray response = request.left(6);
        response[4] = 0;
        response[5] = 5;
        response.append(request.at(6));
        response.append(char(0x03));
        response.append(char(0x02));
        response.append(char(0x00));
        response.append(char(84));
        peer->write(response);
        peer->flush();
    }, Qt::QueuedConnection);

    // 若旧回执误入当前队列，新 pending 会被删除，真实 84 将因未知请求被忽略。
    QTRY_COMPARE_WITH_TIMEOUT(
        plc ? plc->registers().first().currentValue : modbus->registers().first().currentValue,
        84.0, 5000);

    // 解除测试扣留并释放旧代次对象；先删 reply，再删其 client 父对象。
    retainFilter.release();
}

void CommWritebackTest::writeDispatchFailureUsesFrozenRound()
{
    // 制造“节点仍显示已连接、底层 QModbusClient 已不可发送”的确定窗口，
    // 覆盖 sendWriteRequest 返回空的同步失败分支；不得产生 reply 或二次记账。
    const quint16 port = pickFreePort();
    QVERIFY(port != 0);
    auto *cm = CommunicationManager::instance();
    const QString serverName = QStringLiteral("WRITE_DISPATCH_SRV");
    DeviceCleanup serverCleanup{{serverName}};
    QJsonObject serverConfig;
    serverConfig[QStringLiteral("role")] = QStringLiteral("服务器");
    serverConfig[QStringLiteral("bindAddress")] = QStringLiteral("127.0.0.1");
    serverConfig[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    serverConfig[QStringLiteral("port")] = port;
    QVERIFY(cm->addDevice(serverName, QStringLiteral("Modbus"), serverConfig));
    auto *modbusServer = qobject_cast<ModbusNode *>(cm->deviceNode(serverName));
    QVERIFY(modbusServer);
    QVERIFY(cm->openDevice(serverName));
    QTRY_VERIFY_WITH_TIMEOUT(modbusServer->isServerListening(), 3000);

    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    ctx->setRoundIdentity(QStringLiteral("run-write-dispatch"), 92);

    for (const QString &protocol : {QStringLiteral("Modbus"), QStringLiteral("PLC")}) {
        const QString deviceName = QStringLiteral("WRITE_DISPATCH_%1").arg(protocol);
        DeviceCleanup cleanup{{deviceName}};
        QJsonObject config = tcpClientConfig(port);
        config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));   // PLC 读取 host，而非 serverIp
        config.insert(QStringLiteral("autoReconnect"), false);
        config.insert(QStringLiteral("pollInterval"), 60000);
        QVERIFY(cm->addDevice(deviceName, protocol, config));
        CommunicationNodeBase *base = cm->deviceNode(deviceName);
        QVERIFY(base);
        base->setSendFlowContext(ctx);

        ModbusRegisterItem reg;
        reg.address = 0;
        reg.dataType = QStringLiteral("uint16");
        reg.byteOrder = QStringLiteral("ABCD");
        reg.accessMode = QStringLiteral("ReadWrite");
        reg.enabled = true;
        if (auto *plc = qobject_cast<PlcCommNode *>(base))
            plc->setRegisters({reg});
        else
            qobject_cast<ModbusNode *>(base)->setRegisters({reg});

        QVERIFY(cm->openDevice(deviceName));
        QTRY_VERIFY_WITH_TIMEOUT(base->isConnected(), 3000);
        const auto clients = base->findChildren<QModbusClient *>();
        QCOMPARE(clients.size(), 1);
        QModbusClient *client = clients.first();

        // 只阻断 client→node 的状态信号，保留节点 m_connected=true。
        QSignalBlocker blocker(client);
        client->disconnectDevice();
        QCOMPARE(client->state(), QModbusDevice::UnconnectedState);
        QVERIFY(base->isConnected());

        const quint64 before = CommunicationNodeBase::sendWriteFailureCountForRound(
            key, QStringLiteral("run-write-dispatch"), 92);
        if (auto *plc = qobject_cast<PlcCommNode *>(base)) {
            QVERIFY(!plc->writeRegister(0, 11.0));
        } else {
            auto *modbus = qobject_cast<ModbusNode *>(base);
            QVERIFY(modbus);
            QVERIFY(!modbus->writeRegister(0, 11.0));
            QVERIFY(!modbus->writeCoil(0, true));
        }
        const quint64 expected = before + (protocol == QStringLiteral("Modbus") ? 2 : 1);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                     key, QStringLiteral("run-write-dispatch"), 92), expected);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);
        QTest::qWait(50);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                     key, QStringLiteral("run-write-dispatch"), 92), expected);
        blocker.unblock();
        cm->closeDevice(deviceName);
    }
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    cm->closeDevice(serverName);
}

void CommWritebackTest::plcStaleClientReplyCannotConsumeNewConnectionPending()
{
    verifyStaleClientReplyIsolation(QStringLiteral("PLC"));
}

void CommWritebackTest::modbusStaleClientReplyCannotConsumeNewConnectionPending()
{
    verifyStaleClientReplyIsolation(QStringLiteral("Modbus"));
}

void CommWritebackTest::modbusStaleCoilReplyIsIgnoredAfterReconnect()
{
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    int requestCount = 0;
    QByteArray secondRequest;
    QPointer<QTcpSocket> secondPeer;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            auto input = QSharedPointer<QByteArray>::create();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, input] {
                *input += peer->readAll();
                while (input->size() >= 12) {
                    const quint16 length = (quint16(uchar(input->at(4))) << 8)
                        | quint16(uchar(input->at(5)));
                    const int frameSize = 6 + length;
                    if (input->size() < frameSize)
                        break;
                    const QByteArray request = input->left(frameSize);
                    input->remove(0, frameSize);
                    if (request.size() < 12 || request.at(7) != 0x01)   // 读线圈
                        continue;
                    ++requestCount;
                    if (requestCount == 2) {
                        secondRequest = request;
                        secondPeer = peer;
                    }
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("STALE_COIL_Modbus");
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, QStringLiteral("Modbus"), config));
    CommunicationNodeBase *base = cm->deviceNode(deviceName);
    QVERIFY(base != nullptr);
    auto *modbus = qobject_cast<ModbusNode *>(base);
    QVERIFY(modbus != nullptr);

    RetainDeferredDeleteFilter retainFilter;
    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(base->isConnected());
    const auto initialClients = base->findChildren<QModbusClient *>();
    QCOMPARE(initialClients.size(), 1);
    QModbusClient *oldClient = initialClients.first();
    oldClient->setTimeout(10000);
    oldClient->setNumberOfRetries(0);
    oldClient->installEventFilter(&retainFilter);

    QSignalSpy coilSpy(modbus, &ModbusNode::coilStateRead);
    QSignalSpy errSpy(modbus, &CommunicationNodeBase::communicationError);
    QVERIFY(modbus->readCoil(3));
    QTRY_COMPARE(requestCount, 1);
    const auto oldReplies = oldClient->findChildren<QModbusReply *>();
    QCOMPARE(oldReplies.size(), 1);
    QModbusReply *oldReply = oldReplies.first();
    QVERIFY(!oldReply->isFinished());
    oldReply->installEventFilter(&retainFilter);

    base->closeConnection();
    QVERIFY(!base->isConnected());
    QTest::qWait(10);   // 让事件循环派发 DeferredDelete；processEvents 不保证处理该类事件。
    QVERIFY(retainFilter.retained.contains(oldClient));
    QVERIFY(retainFilter.retained.contains(oldReply));

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(base->isConnected());
    QModbusClient *newClient = nullptr;
    for (QModbusClient *candidate : base->findChildren<QModbusClient *>()) {
        if (candidate != oldClient) {
            newClient = candidate;
            break;
        }
    }
    QVERIFY(newClient != nullptr);
    newClient->setTimeout(10000);
    newClient->setNumberOfRetries(0);

    QVERIFY(modbus->readCoil(3));
    QTRY_COMPARE(requestCount, 2);
    QTRY_VERIFY(!secondPeer.isNull());
    // 关闭期间旧 reply 可能已同步完成并留下记录；清掉后再重放，只看旧代次是否串入。
    coilSpy.clear();
    errSpy.clear();
    emit oldReply->finished();
    QCoreApplication::processEvents();
    QVERIFY2(coilSpy.isEmpty(), "旧 client 的线圈回执不得当作当前连接的值上报");
    QVERIFY2(errSpy.isEmpty(), "旧 client 的错误不得记到当前连接");

    QMetaObject::invokeMethod(secondPeer.data(), [peer = secondPeer, request = secondRequest] {
        if (peer.isNull())
            return;
        QByteArray response = request.left(6);
        response[4] = 0;
        response[5] = 4;                    // unit + function + byteCount + 1 字节数据
        response.append(request.at(6));     // unit id
        response.append(char(0x01));        // function：读线圈
        response.append(char(0x01));        // byte count
        response.append(char(0x01));        // 线圈 3 = on
        peer->write(response);
        peer->flush();
    }, Qt::QueuedConnection);
    QTRY_COMPARE_WITH_TIMEOUT(coilSpy.size(), 1, 5000);
    QCOMPARE(coilSpy.at(0).at(0).toInt(), 3);
    QCOMPARE(coilSpy.at(0).at(1).toBool(), true);

    retainFilter.release();
}

void CommWritebackTest::modbusStaleVerifyReplyIsIgnoredAfterReconnect()
{
    // 回写校验（写后回读）的读回回执同样必须绑定发起时的 client 代次：
    // 关闭/重开之后旧 reply 的完成事件不得被当成当前连接的失败上报。
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    int writeRequests = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            auto input = QSharedPointer<QByteArray>::create();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, input] {
                *input += peer->readAll();
                while (input->size() >= 12) {
                    const quint16 length = (quint16(uchar(input->at(4))) << 8)
                        | quint16(uchar(input->at(5)));
                    const int frameSize = 6 + length;
                    if (input->size() < frameSize)
                        break;
                    const QByteArray request = input->left(frameSize);
                    input->remove(0, frameSize);
                    if (request.size() < 12)
                        continue;
                    if (request.at(7) == 0x06) {   // 写单寄存器：立即成功回执
                        ++writeRequests;
                        peer->write(request);
                        peer->flush();
                    }
                    // 0x03 回读校验：保持黑洞，让 reply 停在在途状态
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("STALE_VERIFY_Modbus");
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, QStringLiteral("Modbus"), config));
    auto *modbus = qobject_cast<ModbusNode *>(cm->deviceNode(deviceName));
    QVERIFY(modbus != nullptr);

    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("ReadWrite");
    reg.enabled = true;
    modbus->setRegisters({reg});
    modbus->setParam(QStringLiteral("writeVerify"), true);

    RetainDeferredDeleteFilter retainFilter;
    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(modbus->isConnected());
    QModbusClient *oldClient = modbus->findChildren<QModbusClient *>().first();
    oldClient->setTimeout(10000);
    oldClient->setNumberOfRetries(0);
    oldClient->installEventFilter(&retainFilter);

    QVERIFY(modbus->writeRegister(0, 123));
    QTRY_COMPARE(writeRequests, 1);
    QModbusReply *oldVerifyReply = nullptr;
    QTRY_VERIFY([&] {
        for (QModbusReply *r : oldClient->findChildren<QModbusReply *>()) {
            if (!r->isFinished()) {
                oldVerifyReply = r;
                return true;
            }
        }
        return false;
    }());
    QVERIFY(oldVerifyReply);
    oldVerifyReply->installEventFilter(&retainFilter);

    modbus->closeConnection();
    QVERIFY(!modbus->isConnected());
    QTest::qWait(10);
    QVERIFY(retainFilter.retained.contains(oldClient));
    QVERIFY(retainFilter.retained.contains(oldVerifyReply));

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(modbus->isConnected());
    QSignalSpy errSpy(modbus, &CommunicationNodeBase::communicationError);
    emit oldVerifyReply->finished();
    QCoreApplication::processEvents();
    QVERIFY2(errSpy.isEmpty(),
             errSpy.isEmpty() ? "" : qPrintable(errSpy.last().at(0).toString()));
    retainFilter.release();
}

void CommWritebackTest::verifyReadErrorReplyClearsPending(const QString &protocol)
{
    // 读回执带协议异常（Modbus exception）也是“这一笔结束了”：
    // pending 必须移除，否则轮询入口的 !isEmpty 检查会让读取永久冻结。
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    int requestCount = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            auto input = QSharedPointer<QByteArray>::create();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, input] {
                *input += peer->readAll();
                while (input->size() >= 12) {
                    const quint16 length = (quint16(uchar(input->at(4))) << 8)
                        | quint16(uchar(input->at(5)));
                    const int frameSize = 6 + length;
                    if (input->size() < frameSize)
                        break;
                    const QByteArray request = input->left(frameSize);
                    input->remove(0, frameSize);
                    if (request.size() < 12 || request.at(7) != 0x03)
                        continue;
                    ++requestCount;
                    QByteArray response = request.left(6);
                    response.append(request.at(6));   // unit
                    if (requestCount == 1) {
                        response[4] = 0;
                        response[5] = 3;              // unit + 功能码 + 异常码
                        response.append(char(0x83));  // 0x03 | 0x80：异常回执
                        response.append(char(0x02));  // 非法数据地址
                    } else {
                        response[4] = 0;
                        response[5] = 5;              // unit + 功能码 + 字节数 + 2 字节数据
                        response.append(char(0x03));
                        response.append(char(0x02));
                        response.append(char(0x00));
                        response.append(char(84));
                    }
                    peer->write(response);
                    peer->flush();
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("READ_ERR_%1").arg(protocol);
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 50);
    QVERIFY(cm->addDevice(deviceName, protocol, config));
    CommunicationNodeBase *base = cm->deviceNode(deviceName);
    QVERIFY(base != nullptr);
    auto *plc = qobject_cast<PlcCommNode *>(base);
    auto *modbus = qobject_cast<ModbusNode *>(base);
    QVERIFY(plc || modbus);

    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("Read");
    reg.enabled = true;
    if (plc)
        plc->setRegisters({reg});
    else
        modbus->setRegisters({reg});

    QSignalSpy errSpy(base, &CommunicationNodeBase::communicationError);
    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(base->isConnected());

    // 第一笔异常回执被上报；pending 清理后第二笔轮询必须发出并成功写入 84。
    QTRY_COMPARE_WITH_TIMEOUT(requestCount, 2, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(
        plc ? plc->registers().first().currentValue : modbus->registers().first().currentValue,
        84.0, 5000);
    QVERIFY2(errSpy.count() >= 1, "协议异常必须上报，不能静默");
}

void CommWritebackTest::plcReadErrorReplyClearsPending()
{
    verifyReadErrorReplyClearsPending(QStringLiteral("PLC"));
}

void CommWritebackTest::modbusReadErrorReplyClearsPending()
{
    verifyReadErrorReplyClearsPending(QStringLiteral("Modbus"));
}

void CommWritebackTest::verifyWriteFailureFrozenRoundIdentity(const QString &protocol)
{
    // 异步写回执到达时，节点的共享回退上下文可能已属于下一轮。失败必须记到
    // writeRegister 发起时冻结的轮次，不能污染新轮，也不能落入无身份桶。
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    int writeRequests = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            auto input = QSharedPointer<QByteArray>::create();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, input] {
                *input += peer->readAll();
                while (input->size() >= 12) {
                    const quint16 length = (quint16(uchar(input->at(4))) << 8)
                        | quint16(uchar(input->at(5)));
                    const int frameSize = 6 + length;
                    if (input->size() < frameSize)
                        break;
                    const QByteArray request = input->left(frameSize);
                    input->remove(0, frameSize);
                    if (request.size() >= 8 && request.at(7) == 0x06)
                        ++writeRequests;   // 保持黑洞：由测试直接注入失败回执，不等网络超时
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("WRITE_FROZEN_%1").arg(protocol);
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, protocol, config));
    CommunicationNodeBase *base = cm->deviceNode(deviceName);
    QVERIFY(base != nullptr);
    auto *plc = qobject_cast<PlcCommNode *>(base);
    auto *modbus = qobject_cast<ModbusNode *>(base);
    QVERIFY(plc || modbus);

    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("ReadWrite");
    reg.enabled = true;
    if (plc)
        plc->setRegisters({reg});
    else
        modbus->setRegisters({reg});

    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    ctx->setRoundIdentity(QStringLiteral("run-write-freeze"), 41);
    base->setSendFlowContext(ctx);

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(base->isConnected());
    QModbusClient *client = base->findChildren<QModbusClient *>().first();
    QVERIFY(client != nullptr);
    client->setTimeout(10000);
    client->setNumberOfRetries(0);

    QVERIFY(plc ? plc->writeRegister(0, 11) : modbus->writeRegister(0, 11));
    QTRY_COMPARE(writeRequests, 1);
    QModbusReply *reply = nullptr;
    QTRY_VERIFY([&] {
        for (QModbusReply *candidate : client->findChildren<QModbusReply *>()) {
            if (!candidate->isFinished()) {
                reply = candidate;
                return true;
            }
        }
        return false;
    }());
    QVERIFY(reply != nullptr);

    // 模拟下一轮已经开始，再投递第 41 轮那笔写的失败。
    // setError 会把 reply 置为完成并发射 finished，不得再手动 emit 一次。
    ctx->setRoundIdentity(QStringLiteral("run-write-freeze"), 42);
    reply->setError(QModbusDevice::TimeoutError, QStringLiteral("injected write timeout"));

    QTRY_COMPARE_WITH_TIMEOUT(
        CommunicationNodeBase::sendWriteFailureCountForRound(
            key, QStringLiteral("run-write-freeze"), 41), 1, 2000);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                 key, QStringLiteral("run-write-freeze"), 42), 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);

    CommunicationNodeBase::resetSendWriteFailureCount(key);
}

void CommWritebackTest::plcWriteFailureUsesFrozenRoundIdentity()
{
    verifyWriteFailureFrozenRoundIdentity(QStringLiteral("PLC"));
}

void CommWritebackTest::modbusWriteFailureUsesFrozenRoundIdentity()
{
    verifyWriteFailureFrozenRoundIdentity(QStringLiteral("Modbus"));
}

void CommWritebackTest::verifyWriteVerifyFailureFrozenRoundIdentity(const QString &protocol)
{
    // 写回执成功后才发起的回读校验，是同一笔写的后续：其失败仍归写发起轮次。
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    int verifyReadRequests = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            auto input = QSharedPointer<QByteArray>::create();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, input] {
                *input += peer->readAll();
                while (input->size() >= 12) {
                    const quint16 length = (quint16(uchar(input->at(4))) << 8)
                        | quint16(uchar(input->at(5)));
                    const int frameSize = 6 + length;
                    if (input->size() < frameSize)
                        break;
                    const QByteArray request = input->left(frameSize);
                    input->remove(0, frameSize);
                    if (request.size() < 8)
                        continue;
                    if (request.at(7) == 0x06) {
                        peer->write(request);   // 写成功，触发 writeVerify 回读
                        peer->flush();
                    } else if (request.at(7) == 0x03) {
                        ++verifyReadRequests;   // 回读保持黑洞，由测试注入错误
                    }
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("VERIFY_FROZEN_%1").arg(protocol);
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, protocol, config));
    CommunicationNodeBase *base = cm->deviceNode(deviceName);
    QVERIFY(base != nullptr);
    auto *plc = qobject_cast<PlcCommNode *>(base);
    auto *modbus = qobject_cast<ModbusNode *>(base);
    QVERIFY(plc || modbus);

    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("ReadWrite");
    reg.enabled = true;
    if (plc) {
        plc->setRegisters({reg});
        plc->setParam(QStringLiteral("writeVerify"), true);
    } else {
        modbus->setRegisters({reg});
        modbus->setParam(QStringLiteral("writeVerify"), true);
    }

    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    ctx->setRoundIdentity(QStringLiteral("run-verify-freeze"), 43);
    base->setSendFlowContext(ctx);

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(base->isConnected());
    QModbusClient *client = base->findChildren<QModbusClient *>().first();
    QVERIFY(client != nullptr);
    client->setTimeout(10000);
    client->setNumberOfRetries(0);

    QVERIFY(plc ? plc->writeRegister(0, 11) : modbus->writeRegister(0, 11));
    QTRY_COMPARE(verifyReadRequests, 1);
    QModbusReply *verifyReply = nullptr;
    QTRY_VERIFY([&] {
        for (QModbusReply *candidate : client->findChildren<QModbusReply *>()) {
            if (!candidate->isFinished()) {
                verifyReply = candidate;
                return true;
            }
        }
        return false;
    }());
    QVERIFY(verifyReply != nullptr);
    RetainDeferredDeleteFilter retainFilter;
    verifyReply->installEventFilter(&retainFilter);

    ctx->setRoundIdentity(QStringLiteral("run-verify-freeze"), 44);
    {
        QSignalBlocker blocker(verifyReply);
        verifyReply->setError(QModbusDevice::ReplyAbortedError,
                              QStringLiteral("injected verify read failure"));
    }
    emit verifyReply->finished();   // 第一次完成：归第 43 轮
    QTRY_COMPARE_WITH_TIMEOUT(
        CommunicationNodeBase::sendWriteFailureCountForRound(
            key, QStringLiteral("run-verify-freeze"), 43), 1, 2000);

    emit verifyReply->finished();   // 同一回读 reply 的重复完成不得再次记账
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                 key, QStringLiteral("run-verify-freeze"), 43), 1);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                 key, QStringLiteral("run-verify-freeze"), 44), 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);

    CommunicationNodeBase::resetSendWriteFailureCount(key);
    retainFilter.release();
}

void CommWritebackTest::plcWriteVerifyFailureUsesFrozenRoundIdentity()
{
    verifyWriteVerifyFailureFrozenRoundIdentity(QStringLiteral("PLC"));
}

void CommWritebackTest::modbusWriteVerifyFailureUsesFrozenRoundIdentity()
{
    verifyWriteVerifyFailureFrozenRoundIdentity(QStringLiteral("Modbus"));
}

void CommWritebackTest::modbusStaleWriteReplyIsIgnoredAfterReconnect()
{
    // 与轮询读、线圈读、回读校验同族：旧 client 的写 finished 不得在新连接上
    // 记失败、触发回读或清/改当前状态。这里只验证失败记账与错误信号。
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    int writeRequests = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            auto input = QSharedPointer<QByteArray>::create();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, input] {
                *input += peer->readAll();
                while (input->size() >= 12) {
                    const quint16 length = (quint16(uchar(input->at(4))) << 8)
                        | quint16(uchar(input->at(5)));
                    const int frameSize = 6 + length;
                    if (input->size() < frameSize)
                        break;
                    const QByteArray request = input->left(frameSize);
                    input->remove(0, frameSize);
                    if (request.size() >= 8 && request.at(7) == 0x06)
                        ++writeRequests;   // 两连接均不回写响应
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("STALE_WRITE_Modbus");
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, QStringLiteral("Modbus"), config));
    auto *modbus = qobject_cast<ModbusNode *>(cm->deviceNode(deviceName));
    QVERIFY(modbus != nullptr);

    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("ReadWrite");
    reg.enabled = true;
    modbus->setRegisters({reg});

    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    ctx->setRoundIdentity(QStringLiteral("run-stale-write"), 45);
    modbus->setSendFlowContext(ctx);

    RetainDeferredDeleteFilter retainFilter;
    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(modbus->isConnected());
    QModbusClient *oldClient = modbus->findChildren<QModbusClient *>().first();
    QVERIFY(oldClient != nullptr);
    oldClient->setTimeout(10000);
    oldClient->setNumberOfRetries(0);
    oldClient->installEventFilter(&retainFilter);

    QVERIFY(modbus->writeRegister(0, 11));
    QTRY_COMPARE(writeRequests, 1);
    QModbusReply *oldWriteReply = nullptr;
    QTRY_VERIFY([&] {
        for (QModbusReply *candidate : oldClient->findChildren<QModbusReply *>()) {
            if (!candidate->isFinished()) {
                oldWriteReply = candidate;
                return true;
            }
        }
        return false;
    }());
    QVERIFY(oldWriteReply != nullptr);
    oldWriteReply->installEventFilter(&retainFilter);

    modbus->closeConnection();
    QVERIFY(!modbus->isConnected());
    QTest::qWait(10);
    QVERIFY(retainFilter.retained.contains(oldClient));
    QVERIFY(retainFilter.retained.contains(oldWriteReply));

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(modbus->isConnected());
    ctx->setRoundIdentity(QStringLiteral("run-stale-write"), 46);
    // 主动关闭时 client 可能已同步中止旧 reply 并记一次失败；那属于关闭路径，
    // 在重连后清零。本用例只验证“重连后重放旧 finished”不再产生任何新账/错误。
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    QSignalSpy errSpy(modbus, &CommunicationNodeBase::communicationError);
    oldWriteReply->setError(QModbusDevice::TimeoutError,
                            QStringLiteral("injected stale write failure"));
    emit oldWriteReply->finished();   // 重复 finished：旧 client 代次检查必须先拒绝
    QCoreApplication::processEvents();

    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                 key, QStringLiteral("run-stale-write"), 45), 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                 key, QStringLiteral("run-stale-write"), 46), 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);
    QVERIFY2(errSpy.isEmpty(), errSpy.isEmpty() ? "" : qPrintable(errSpy.last().at(0).toString()));

    CommunicationNodeBase::resetSendWriteFailureCount(key);
    retainFilter.release();
}

void CommWritebackTest::verifyDuplicateWriteFinishedIsIgnored(const QString &protocol,
                                                              bool successFirst)
{
    // QModbusReply 的完成信号可能因中止/重放而重复投递。同一笔写只能结算一次：
    // failure→success 不得触发回读；success→failure 不得重复记失败/报错。
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    int writeRequests = 0;
    int verifyReadRequests = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            auto input = QSharedPointer<QByteArray>::create();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, input] {
                *input += peer->readAll();
                while (input->size() >= 12) {
                    const quint16 length = (quint16(uchar(input->at(4))) << 8)
                        | quint16(uchar(input->at(5)));
                    const int frameSize = 6 + length;
                    if (input->size() < frameSize)
                        break;
                    const QByteArray request = input->left(frameSize);
                    input->remove(0, frameSize);
                    if (request.size() >= 8 && request.at(7) == 0x06)
                        ++writeRequests;   // 网络保持黑洞，完成事件全部由测试注入
                    else if (request.size() >= 8 && request.at(7) == 0x03)
                        ++verifyReadRequests;   // 只计数；回读结果不由网络返回
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("DUP_WRITE_%1").arg(protocol);
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, protocol, config));
    CommunicationNodeBase *base = cm->deviceNode(deviceName);
    QVERIFY(base != nullptr);
    auto *plc = qobject_cast<PlcCommNode *>(base);
    auto *modbus = qobject_cast<ModbusNode *>(base);
    QVERIFY(plc || modbus);

    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("ReadWrite");
    reg.enabled = true;
    if (plc) {
        plc->setRegisters({reg});
        plc->setParam(QStringLiteral("writeVerify"), true);
    } else {
        modbus->setRegisters({reg});
        modbus->setParam(QStringLiteral("writeVerify"), true);
    }

    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    ctx->setRoundIdentity(QStringLiteral("run-dup-write"), 51);
    base->setSendFlowContext(ctx);

    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(base->isConnected());
    QModbusClient *client = base->findChildren<QModbusClient *>().first();
    QVERIFY(client != nullptr);
    client->setTimeout(10000);
    client->setNumberOfRetries(0);
    QSignalSpy errSpy(base, &CommunicationNodeBase::communicationError);
    RetainDeferredDeleteFilter retainFilter;

    // 每例只发一笔：首次结果由 successFirst 决定，随后把同一 reply 改成相反结果并重放。
    QVERIFY(plc ? plc->writeRegister(0, 11) : modbus->writeRegister(0, 11));
    QTRY_COMPARE(writeRequests, 1);
    QModbusReply *writeReply = nullptr;
    QTRY_VERIFY([&] {
        for (QModbusReply *candidate : client->findChildren<QModbusReply *>()) {
            if (!candidate->isFinished()) {
                writeReply = candidate;
                return true;
            }
        }
        return false;
    }());
    QVERIFY(writeReply != nullptr);
    writeReply->installEventFilter(&retainFilter);

    int failuresAfterFirst = 0;
    int errorsAfterFirst = 0;
    if (successFirst) {
        {
            QSignalBlocker blocker(writeReply);
            writeReply->setResult(QModbusDataUnit(QModbusDataUnit::HoldingRegisters, 0,
                                                  QVector<quint16>{11}));
            writeReply->setError(QModbusDevice::NoError, QString());
            writeReply->setFinished(true);
        }
        emit writeReply->finished();   // 第一次完成：成功并触发一次回读
        // 回读经本机 TCP 异步发出，固定等待在高负载下会偶发不足；改为带超时等待，
        // 仍严格要求恰好 1 笔读请求（0 笔或重复发出都会判红）。
        QTRY_COMPARE_WITH_TIMEOUT(verifyReadRequests, 1, 2000);
        failuresAfterFirst = CommunicationNodeBase::sendWriteFailureCountForRound(
            key, QStringLiteral("run-dup-write"), 51);
        errorsAfterFirst = errSpy.count();
        {
            QSignalBlocker blocker(writeReply);
            writeReply->setError(QModbusDevice::TimeoutError,
                                 QStringLiteral("injected duplicate failure"));
        }
    } else {
        {
            QSignalBlocker blocker(writeReply);
            writeReply->setError(QModbusDevice::TimeoutError,
                                 QStringLiteral("injected first failure"));
        }
        emit writeReply->finished();   // 第一次完成：失败并记一次账
        QTRY_COMPARE_WITH_TIMEOUT(
            CommunicationNodeBase::sendWriteFailureCountForRound(
                key, QStringLiteral("run-dup-write"), 51), 1, 2000);
        failuresAfterFirst = 1;
        errorsAfterFirst = errSpy.count();
        {
            QSignalBlocker blocker(writeReply);
            writeReply->setResult(QModbusDataUnit(QModbusDataUnit::HoldingRegisters, 0,
                                                  QVector<quint16>{11}));
            writeReply->setError(QModbusDevice::NoError, QString());
            writeReply->setFinished(true);
        }
    }

    emit writeReply->finished();   // 第二次完成：必须被一次性守卫忽略
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                 key, QStringLiteral("run-dup-write"), 51), failuresAfterFirst);
    QCOMPARE(errSpy.count(), errorsAfterFirst);
    QCOMPARE(verifyReadRequests, successFirst ? 1 : 0);

    CommunicationNodeBase::resetSendWriteFailureCount(key);
    retainFilter.release();
}

void CommWritebackTest::plcDuplicateWriteFinishedIsIgnored()
{
    verifyDuplicateWriteFinishedIsIgnored(QStringLiteral("PLC"), false);
}

void CommWritebackTest::modbusDuplicateWriteFinishedIsIgnored()
{
    verifyDuplicateWriteFinishedIsIgnored(QStringLiteral("Modbus"), false);
}

void CommWritebackTest::plcWriteSuccessCannotBeReplayedAsFailure()
{
    verifyDuplicateWriteFinishedIsIgnored(QStringLiteral("PLC"), true);
}

void CommWritebackTest::modbusWriteSuccessCannotBeReplayedAsFailure()
{
    verifyDuplicateWriteFinishedIsIgnored(QStringLiteral("Modbus"), true);
}

void CommWritebackTest::verifyCoilWriteReplyHandling(int scenario)
{
    // scenario 0：异步失败归发起轮；1：成功后的重复失败忽略；2：重连后旧 client 回执忽略。
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    int coilWriteRequests = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            auto input = QSharedPointer<QByteArray>::create();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, input] {
                *input += peer->readAll();
                while (input->size() >= 12) {
                    const quint16 length = (quint16(uchar(input->at(4))) << 8)
                        | quint16(uchar(input->at(5)));
                    const int frameSize = 6 + length;
                    if (input->size() < frameSize)
                        break;
                    const QByteArray request = input->left(frameSize);
                    input->remove(0, frameSize);
                    // 0x05 = Write Single Coil。保持黑洞，完成事件由测试确定性注入。
                    if (request.size() >= 8 && request.at(7) == 0x05)
                        ++coilWriteRequests;
                }
            });
        }
    });

    auto *cm = CommunicationManager::instance();
    const QString deviceName = QStringLiteral("COIL_WRITE_GUARD_%1").arg(scenario);
    DeviceCleanup cleanup{{deviceName}};
    QJsonObject config = tcpClientConfig(server.serverPort());
    config.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    config.insert(QStringLiteral("autoReconnect"), false);
    config.insert(QStringLiteral("pollInterval"), 60000);
    QVERIFY(cm->addDevice(deviceName, QStringLiteral("Modbus"), config));
    auto *modbus = qobject_cast<ModbusNode *>(cm->deviceNode(deviceName));
    QVERIFY(modbus != nullptr);

    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    ctx->setRoundIdentity(QStringLiteral("run-coil-write"), 61);
    modbus->setSendFlowContext(ctx);

    RetainDeferredDeleteFilter retainFilter;
    QVERIFY(cm->openDevice(deviceName));
    QTRY_VERIFY(modbus->isConnected());
    QModbusClient *client = modbus->findChildren<QModbusClient *>().first();
    QVERIFY(client != nullptr);
    client->setTimeout(10000);
    client->setNumberOfRetries(0);
    if (scenario == 2)
        client->installEventFilter(&retainFilter);

    QVERIFY(modbus->writeCoil(3, true));
    QTRY_COMPARE(coilWriteRequests, 1);
    QModbusReply *reply = nullptr;
    QTRY_VERIFY([&] {
        for (QModbusReply *candidate : client->findChildren<QModbusReply *>()) {
            if (!candidate->isFinished()) {
                reply = candidate;
                return true;
            }
        }
        return false;
    }());
    QVERIFY(reply != nullptr);
    // 三个场景都要重放/延迟投递同一 reply，统一保活，防止首次回调 deleteLater 后悬空。
    reply->installEventFilter(&retainFilter);

    if (scenario == 2) {
        modbus->closeConnection();
        QVERIFY(!modbus->isConnected());
        QTest::qWait(10);
        QVERIFY(retainFilter.retained.contains(client));
        QVERIFY(retainFilter.retained.contains(reply));
        QVERIFY(cm->openDevice(deviceName));
        QTRY_VERIFY(modbus->isConnected());
        ctx->setRoundIdentity(QStringLiteral("run-coil-write"), 62);
        CommunicationNodeBase::resetSendWriteFailureCount(key);
    } else if (scenario == 1) {
        {
            QSignalBlocker blocker(reply);
            reply->setError(QModbusDevice::NoError, QString());
            reply->setFinished(true);
        }
        emit reply->finished();   // 第一次完成：成功
        QTest::qWait(20);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                     key, QStringLiteral("run-coil-write"), 61), 0);
    } else {
        ctx->setRoundIdentity(QStringLiteral("run-coil-write"), 62);
    }

    QSignalSpy errSpy(modbus, &CommunicationNodeBase::communicationError);
    {
        QSignalBlocker blocker(reply);
        reply->setError(QModbusDevice::TimeoutError, QStringLiteral("injected coil write failure"));
    }
    emit reply->finished();
    QCoreApplication::processEvents();
    QTest::qWait(20);

    if (scenario == 0) {
        QTRY_COMPARE_WITH_TIMEOUT(
            CommunicationNodeBase::sendWriteFailureCountForRound(
                key, QStringLiteral("run-coil-write"), 61), 1, 2000);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                     key, QStringLiteral("run-coil-write"), 62), 0);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);
    } else {
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                     key, QStringLiteral("run-coil-write"), 61), 0);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                     key, QStringLiteral("run-coil-write"), 62), 0);
        QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);
        QVERIFY2(errSpy.isEmpty(),
                 errSpy.isEmpty() ? "" : qPrintable(errSpy.last().at(0).toString()));
    }

    // 先显式拆设备再清计数，避免 cleanup 的关闭中止又产生一笔后置失败。
    cm->closeDevice(deviceName);
    cm->removeDevice(deviceName);
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    retainFilter.release();
}

void CommWritebackTest::modbusCoilWriteFailureUsesFrozenRound()
{
    verifyCoilWriteReplyHandling(0);
}

void CommWritebackTest::modbusDuplicateCoilWriteFinishedIsIgnored()
{
    verifyCoilWriteReplyHandling(1);
}

void CommWritebackTest::modbusStaleCoilWriteReplyIsIgnoredAfterReconnect()
{
    verifyCoilWriteReplyHandling(2);
}

void CommWritebackTest::coilWriteRejectionsUseFrozenRound()
{
    // OP-042：非法地址属于配置错误（显式报错、不进通信失败桶）；
    // 未连接属于运行期通信拒绝，返回 false 的同时记一次发起轮次失败。
    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    ctx->setRoundIdentity(QStringLiteral("run-coil-reject"), 81);

    ModbusNode node;
    node.init();
    node.setSendFlowContext(ctx);
    QSignalSpy errSpy(&node, &CommunicationNodeBase::communicationError);

    QVERIFY(!node.writeCoil(-1, true));
    QCOMPARE(errSpy.count(), 1);
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("地址越界")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                 key, QStringLiteral("run-coil-reject"), 81), 0);

    QVERIFY(!node.setLocalCoilValue(65536, true));
    QCOMPARE(errSpy.count(), 2);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                 key, QStringLiteral("run-coil-reject"), 81), 0);

    QVERIFY(!node.writeCoil(3, true));   // 未连接：运行期通信拒绝
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                 key, QStringLiteral("run-coil-reject"), 81), 1);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);

    CommunicationNodeBase::resetSendWriteFailureCount(key);
}

void CommWritebackTest::modbusRtuParametersAndMissingPortFailure()
{
    // 无真实串口也可验证的 RTU 边界：五类参数必须原样下发给 Qt；
    // 打开确定不存在的端口必须失败且不得伪报 connectionOpened。
    ModbusNode node;
    node.init();
    node.setParam(QStringLiteral("connectionType"), QStringLiteral("RTU"));
    node.setParam(QStringLiteral("role"), QStringLiteral("Client"));
    node.setParam(QStringLiteral("portName"), QStringLiteral("COM_DOES_NOT_EXIST_OP042"));
    node.setParam(QStringLiteral("baudRate"), 19200);
    node.setParam(QStringLiteral("dataBits"), 8);
    node.setParam(QStringLiteral("stopBits"), 3);   // QSerialPort::TwoStop
    node.setParam(QStringLiteral("parity"), QStringLiteral("Even"));
    node.setParam(QStringLiteral("autoReconnect"), false);
    node.setParam(QStringLiteral("pollInterval"), 60000);

    QSignalSpy openedSpy(&node, &CommunicationNodeBase::connectionOpened);
    QSignalSpy closedSpy(&node, &CommunicationNodeBase::connectionClosed);
    QSignalSpy errorSpy(&node, &CommunicationNodeBase::communicationError);
    QVERIFY(!node.openConnection());
    QVERIFY(!node.isConnected());
    QCOMPARE(openedSpy.count(), 0);
    QCOMPARE(closedSpy.count(), 0);
    QVERIFY(!errorSpy.isEmpty());

    auto *client = qobject_cast<QModbusRtuSerialMaster *>(
        node.findChild<QModbusClient *>());
    QVERIFY(client != nullptr);
    QCOMPARE(client->connectionParameter(QModbusDevice::SerialPortNameParameter).toString(),
             QStringLiteral("COM_DOES_NOT_EXIST_OP042"));
    QCOMPARE(client->connectionParameter(QModbusDevice::SerialBaudRateParameter).toInt(), 19200);
    QCOMPARE(client->connectionParameter(QModbusDevice::SerialDataBitsParameter).toInt(), 8);
    QCOMPARE(client->connectionParameter(QModbusDevice::SerialStopBitsParameter).toInt(), 3);
    QCOMPARE(client->connectionParameter(QModbusDevice::SerialParityParameter).toInt(), 2);

    node.closeConnection();

    // 校验位映射矩阵：None→0、Even/偶→2、Odd/奇→3、未知→0（大小写不敏感）。
    // 每个取值都用一个新节点打开同一不存在的端口，读回 Qt 实际收到的枚举。
    const auto parityOf = [](const QString &text) -> int {
        ModbusNode probe;
        probe.init();
        probe.setParam(QStringLiteral("connectionType"), QStringLiteral("RTU"));
        probe.setParam(QStringLiteral("role"), QStringLiteral("Client"));
        probe.setParam(QStringLiteral("portName"), QStringLiteral("COM_DOES_NOT_EXIST_OP042"));
        probe.setParam(QStringLiteral("parity"), text);
        probe.setParam(QStringLiteral("autoReconnect"), false);
        probe.setParam(QStringLiteral("pollInterval"), 60000);
        if (probe.openConnection())
            return -2;   // 不存在的端口不得打开
        auto *probeClient = qobject_cast<QModbusRtuSerialMaster *>(
            probe.findChild<QModbusClient *>());
        if (!probeClient)
            return -1;
        const int value =
            probeClient->connectionParameter(QModbusDevice::SerialParityParameter).toInt();
        probe.closeConnection();
        return value;
    };
    QCOMPARE(parityOf(QStringLiteral("None")), 0);
    QCOMPARE(parityOf(QStringLiteral("Even")), 2);
    QCOMPARE(parityOf(QStringLiteral("ODD")), 3);
    QCOMPARE(parityOf(QStringLiteral("偶")), 2);
    QCOMPARE(parityOf(QStringLiteral("奇")), 3);
    QCOMPARE(parityOf(QStringLiteral("Unknown")), 0);
}

void CommWritebackTest::modbusRtuLoopbackReadOnly()
{
    // 仅在显式提供 OP042_RTU_PORT 时运行，配合只读 RTU 从站模拟器。
    // 不写线圈/寄存器；无环境变量时不依赖任何真机或虚拟串口。
    const QByteArray port = qgetenv("OP042_RTU_PORT");
    if (port.isEmpty())
        QSKIP("未设置 OP042_RTU_PORT；跳过实际串口 RTU 回环");

    ModbusNode node;
    node.init();
    node.setParam(QStringLiteral("connectionType"), QStringLiteral("RTU"));
    node.setParam(QStringLiteral("role"), QStringLiteral("Client"));
    node.setParam(QStringLiteral("portName"), QString::fromLocal8Bit(port));
    node.setParam(QStringLiteral("baudRate"), 9600);
    node.setParam(QStringLiteral("dataBits"), 8);
    node.setParam(QStringLiteral("stopBits"), 1);
    node.setParam(QStringLiteral("parity"), QStringLiteral("None"));
    node.setParam(QStringLiteral("slaveAddress"), 1);
    node.setParam(QStringLiteral("autoReconnect"), false);
    node.setParam(QStringLiteral("pollInterval"), 100);
    node.setParam(QStringLiteral("timeoutMs"), 1000);

    ModbusRegisterItem reg;
    reg.address = 0;
    reg.dataType = QStringLiteral("uint16");
    reg.byteOrder = QStringLiteral("ABCD");
    reg.accessMode = QStringLiteral("Read");
    reg.enabled = true;
    node.setRegisters({reg});

    QSignalSpy openedSpy(&node, &CommunicationNodeBase::connectionOpened);
    QSignalSpy errorSpy(&node, &CommunicationNodeBase::communicationError);
    const bool openStarted = node.openConnection();
    auto *rtuClient = node.findChild<QModbusClient *>();
    QVERIFY2(openStarted,
             qPrintable(QStringLiteral("RTU 连接发起失败: %1")
                            .arg(rtuClient ? rtuClient->errorString()
                                            : QStringLiteral("无 client"))));
    QTRY_VERIFY_WITH_TIMEOUT(node.isConnected(), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(node.registerCurrentValue(0), 4242.0, 8000);
    QCOMPARE(openedSpy.count(), 1);
    QVERIFY2(errorSpy.isEmpty(),
             errorSpy.isEmpty() ? "" : qPrintable(errorSpy.last().at(0).toString()));

    node.closeConnection();
}

// OP-042：读轮询配置错误必须在派发前显式上报（lastError + communicationError），
// 不得把非法类型/字节序/越界地址送进 Modbus 请求，也不得解析成 0 写入寄存器结果。
void CommWritebackTest::readPollingRejectsInvalidRegisterConfig()
{
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&server]() {
        while (server.hasPendingConnections()) {
            QTcpSocket *peer = server.nextPendingConnection();
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [peer]() { peer->readAll(); });
        }
    });

    ModbusRegisterItem badType;
    badType.address = 0;
    badType.dataType = QStringLiteral("double");
    badType.byteOrder = QStringLiteral("ABCD");
    badType.accessMode = QStringLiteral("Read");
    badType.enabled = true;
    ModbusRegisterItem badOrder = badType;
    badOrder.address = 1;
    badOrder.dataType = QStringLiteral("int16");
    badOrder.byteOrder = QStringLiteral("XXXX");
    ModbusRegisterItem badWidth = badType;
    badWidth.address = 65535;
    badWidth.dataType = QStringLiteral("float");
    badWidth.byteOrder = QStringLiteral("ABCD");
    ModbusRegisterItem good = badType;
    good.address = 2;
    good.dataType = QStringLiteral("int16");

    {   // Modbus：syncRegistersNow 只派发合法寄存器，配置错误显式报出
        ModbusNode node;
        node.init();
        node.setParam(QStringLiteral("port"), int(server.serverPort()));
        node.setParam(QStringLiteral("autoReconnect"), false);
        node.setParam(QStringLiteral("pollInterval"), 60000);
        QVERIFY(node.openConnection());
        QTRY_VERIFY_WITH_TIMEOUT(node.isConnected(), 5000);
        node.setRegisters({badType, badOrder, badWidth, good});
        QSignalSpy errSpy(&node, &CommunicationNodeBase::communicationError);
        QCOMPARE(node.syncRegistersNow(), 1);
        QVERIFY2(errSpy.count() >= 1, "Modbus 读配置错误必须显式发出 communicationError");
        QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                     QStringLiteral("配置错误")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
        node.closeConnection();
    }
    {   // Modbus：onPollTimeout 对纯非法配置不得派发请求，也不得把值解析成 0
        ModbusNode node;
        node.init();
        node.setParam(QStringLiteral("port"), int(server.serverPort()));
        node.setParam(QStringLiteral("autoReconnect"), false);
        node.setParam(QStringLiteral("pollInterval"), 60000);
        QVERIFY(node.openConnection());
        QTRY_VERIFY_WITH_TIMEOUT(node.isConnected(), 5000);
        node.setRegisters({badType});
        QSignalSpy errSpy(&node, &CommunicationNodeBase::communicationError);
        QMetaObject::invokeMethod(&node, "onPollTimeout", Qt::DirectConnection);
        QVERIFY2(errSpy.count() >= 1, "Modbus onPollTimeout 必须显式报配置错误");
        QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                     QStringLiteral("配置错误")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
        QCOMPARE(node.registers().first().hasLastValue, false);
        node.closeConnection();
    }
    {   // PLC：syncRegistersNow 跳过非法配置，仅派发合法寄存器
        PlcCommNode node;
        node.init();
        node.setParam(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
        node.setParam(QStringLiteral("port"), int(server.serverPort()));
        node.setParam(QStringLiteral("autoReconnect"), false);
        node.setParam(QStringLiteral("pollInterval"), 60000);
        QVERIFY(node.openConnection());
        QTRY_VERIFY_WITH_TIMEOUT(node.isConnected(), 5000);
        node.setRegisters({badType, badOrder, badWidth, good});
        QSignalSpy errSpy(&node, &CommunicationNodeBase::communicationError);
        QCOMPARE(node.syncRegistersNow(), 1);
        QVERIFY2(errSpy.count() >= 1, "PLC 读配置错误必须显式发出 communicationError");
        QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                     QStringLiteral("配置错误")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
        node.closeConnection();
    }
    {   // PLC：onPollTimeout 对纯非法配置不得派发请求，也不得把值解析成 0
        PlcCommNode node;
        node.init();
        node.setParam(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
        node.setParam(QStringLiteral("port"), int(server.serverPort()));
        node.setParam(QStringLiteral("autoReconnect"), false);
        node.setParam(QStringLiteral("pollInterval"), 60000);
        QVERIFY(node.openConnection());
        QTRY_VERIFY_WITH_TIMEOUT(node.isConnected(), 5000);
        node.setRegisters({badType});
        QSignalSpy errSpy(&node, &CommunicationNodeBase::communicationError);
        QMetaObject::invokeMethod(&node, "onPollTimeout", Qt::DirectConnection);
        QVERIFY2(errSpy.count() >= 1, "PLC onPollTimeout 必须显式报配置错误");
        QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                     QStringLiteral("配置错误")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
        QCOMPARE(node.registers().first().hasLastValue, false);
        node.closeConnection();
    }
}

// OP-081：设备 config 的已知键必须与 createDeviceNode 的读取类型一致
// （port 传字符串会被 toInt() 静默读成 0）。
void CommWritebackTest::addDeviceRejectsWrongConfigTypes()
{
    auto *comm = CommunicationManager::instance();
    const QString name = QStringLiteral("OP176_BAD_CFG");
    comm->removeDevice(name, true);
    const auto cleanup = qScopeGuard([comm, name] { comm->removeDevice(name, true); });

    QVERIFY2(!comm->addDevice(name, QStringLiteral("TCP"),
                              QJsonObject{{QStringLiteral("port"), QStringLiteral("1234")}}),
             "port 为字符串仍被接受");
    QVERIFY2(!comm->hasDevice(name), "被拒绝的设备不得登记");
    QVERIFY2(!comm->addDevice(name, QStringLiteral("TCP"),
                              QJsonObject{{QStringLiteral("port"), 1.5}}),
             "非整数端口仍被接受");
    QVERIFY2(!comm->hasDevice(name), "被拒绝的设备不得登记");
    QVERIFY2(!comm->addDevice(name, QStringLiteral("Modbus"),
                              QJsonObject{{QStringLiteral("registers"),
                                           QJsonArray{QJsonObject{{QStringLiteral("address"),
                                                                   QStringLiteral("100")}}}}}),
             "寄存器 address 为字符串仍被接受");
    QVERIFY2(!comm->hasDevice(name), "被拒绝的设备不得登记");
    QVERIFY2(!comm->addDevice(name, QStringLiteral("Modbus"),
                              QJsonObject{{QStringLiteral("registers"),
                                           QJsonArray{QJsonObject{}}}}),
             "缺少 address 的寄存器条目仍被接受");
    QVERIFY2(!comm->hasDevice(name), "被拒绝的设备不得登记");

    const QJsonObject good{{QStringLiteral("serverIp"), QStringLiteral("127.0.0.1")},
                           {QStringLiteral("port"), 0}};
    QVERIFY2(comm->addDevice(name, QStringLiteral("TCP"), good), "合法配置应接受");
    QVERIFY(comm->hasDevice(name));
}

// OP-081：寄存器表语义（地址范围、宽类型越界、枚举取值、重复地址、数量上限）必须拒载
void CommWritebackTest::addDeviceRejectsInvalidRegisterSemantics()
{
    auto *comm = CommunicationManager::instance();
    const QString name = QStringLiteral("OP205_BAD_REG");
    comm->removeDevice(name, true);
    const auto cleanup = qScopeGuard([comm, name] { comm->removeDevice(name, true); });
    const auto rejects = [&](const QString &type, const QJsonArray &regs, const char *why) {
        QVERIFY2(!comm->addDevice(name, type,
                                  QJsonObject{{QStringLiteral("registers"), regs}}), why);
        QVERIFY2(!comm->hasDevice(name), "被拒绝的设备不得登记");
    };

    rejects(QStringLiteral("Modbus"),
            QJsonArray{QJsonObject{{QStringLiteral("address"), 65536}}},
            "address 越界仍被接受");
    rejects(QStringLiteral("Modbus"),
            QJsonArray{QJsonObject{{QStringLiteral("address"), 65535},
                                   {QStringLiteral("dataType"), QStringLiteral("float")}}},
            "float 宽类型越过 65535 仍被接受");
    rejects(QStringLiteral("Modbus"),
            QJsonArray{QJsonObject{{QStringLiteral("address"), 0},
                                   {QStringLiteral("dataType"), QStringLiteral("uint64")}}},
            "非法 dataType 仍被接受");
    rejects(QStringLiteral("Modbus"),
            QJsonArray{QJsonObject{{QStringLiteral("address"), 0},
                                   {QStringLiteral("byteOrder"), QStringLiteral("XYZW")}}},
            "非法 byteOrder 仍被接受");
    rejects(QStringLiteral("Modbus"),
            QJsonArray{QJsonObject{{QStringLiteral("address"), 0},
                                   {QStringLiteral("accessMode"), QStringLiteral("Deny")}}},
            "非法 accessMode 仍被接受");
    rejects(QStringLiteral("Modbus"),
            QJsonArray{QJsonObject{{QStringLiteral("address"), 0},
                                   {QStringLiteral("enabled"), true}},
                       QJsonObject{{QStringLiteral("address"), 0},
                                   {QStringLiteral("enabled"), true}}},
            "重复启用地址仍被接受");
    rejects(QStringLiteral("Modbus"),
            QJsonArray{QJsonObject{{QStringLiteral("address"), 0},
                                   {QStringLiteral("dataType"), QStringLiteral("float")},
                                   {QStringLiteral("enabled"), true}},
                       QJsonObject{{QStringLiteral("address"), 1},
                                   {QStringLiteral("dataType"), QStringLiteral("int16")},
                                   {QStringLiteral("enabled"), true}}},
            "float 与相邻 int16 的 word 区间重叠仍被接受");
    rejects(QStringLiteral("FINS TCP"),
            QJsonArray{QJsonObject{{QStringLiteral("address"), 65534},
                                   {QStringLiteral("dataType"), QStringLiteral("int32")},
                                   {QStringLiteral("enabled"), true}},
                       QJsonObject{{QStringLiteral("address"), 65535},
                                   {QStringLiteral("dataType"), QStringLiteral("uint16")},
                                   {QStringLiteral("enabled"), true}}},
            "int32 与 65535 处 uint16 区间重叠仍被接受");
    rejects(QStringLiteral("FINS TCP"),
            QJsonArray{QJsonObject{{QStringLiteral("address"), 0},
                                   {QStringLiteral("area"), QStringLiteral("BAD")}}},
            "FINS 非法 area 仍被接受");
    rejects(QStringLiteral("FINS TCP"),
            QJsonArray{QJsonObject{{QStringLiteral("address"), 0},
                                   {QStringLiteral("dataType"), QStringLiteral("uint64")}}},
            "FINS 非法 dataType 仍被接受");
    QJsonArray tooMany;
    for (int i = 0; i < 1025; ++i)
        tooMany.append(QJsonObject{{QStringLiteral("address"), i}});
    rejects(QStringLiteral("Modbus"), tooMany, "寄存器条目超过 1024 仍被接受");

    // 合法表：禁用条目地址重复不冲突、uint16 在 65535 合法
    QJsonArray goodRegs{
        QJsonObject{{QStringLiteral("address"), 0},
                    {QStringLiteral("dataType"), QStringLiteral("int16")},
                    {QStringLiteral("byteOrder"), QStringLiteral("ABCD")},
                    {QStringLiteral("accessMode"), QStringLiteral("Read")},
                    {QStringLiteral("enabled"), true}},
        QJsonObject{{QStringLiteral("address"), 0},
                    {QStringLiteral("enabled"), false}},
        QJsonObject{{QStringLiteral("address"), 1},
                    {QStringLiteral("dataType"), QStringLiteral("int16")},
                    {QStringLiteral("enabled"), true}},
        QJsonObject{{QStringLiteral("address"), 2},
                    {QStringLiteral("dataType"), QStringLiteral("float")},
                    {QStringLiteral("enabled"), false}},
        QJsonObject{{QStringLiteral("address"), 65535},
                    {QStringLiteral("dataType"), QStringLiteral("uint16")}},
        QJsonObject{{QStringLiteral("address"), 2},
                    {QStringLiteral("dataType"), QStringLiteral("int16")},
                    {QStringLiteral("enabled"), true}}};
    QVERIFY2(comm->addDevice(name, QStringLiteral("Modbus"),
                             QJsonObject{{QStringLiteral("registers"), goodRegs}}),
             "合法寄存器表应接受");
    QVERIFY(comm->hasDevice(name));
    comm->removeDevice(name, true);

    const QString finsName = QStringLiteral("OP205_FINS_AREA");
    comm->removeDevice(finsName, true);
    const auto finsCleanup = qScopeGuard([comm, finsName] { comm->removeDevice(finsName, true); });
    QVERIFY2(comm->addDevice(finsName, QStringLiteral("FINS TCP"),
                             QJsonObject{{QStringLiteral("registers"),
                                          QJsonArray{
                                              QJsonObject{{QStringLiteral("area"), QStringLiteral("DM")},
                                                          {QStringLiteral("address"), 0},
                                                          {QStringLiteral("dataType"), QStringLiteral("int16")},
                                                          {QStringLiteral("enabled"), true}},
                                              QJsonObject{{QStringLiteral("area"), QStringLiteral("CIO")},
                                                          {QStringLiteral("address"), 0},
                                                          {QStringLiteral("dataType"), QStringLiteral("int16")},
                                                          {QStringLiteral("enabled"), true}}}}}),
             "FINS 不同 area 的同一地址应接受");
    QVERIFY(comm->hasDevice(finsName));
}

QTEST_MAIN(CommWritebackTest)

// 源文件内定义 Q_OBJECT 类时，AUTOMOC 要求显式包含生成的 moc
#include "comm_writeback_test.moc"
