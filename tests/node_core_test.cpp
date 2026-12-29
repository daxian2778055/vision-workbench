// 节点核心功能单元测试（Qt Test 框架）
// 测试：节点创建、参数管理、序列化（toJson/fromJson）、端口管理
#include <QtTest/QtTest>
#include <QObject>
#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <cmath>
#include <memory>

// 节点头文件
#include "ProjectPaths.h"
#include "OpencvThresholdNode.h"
#include "OpencvAdaptiveThresholdNode.h"
#include "OpencvCropNode.h"
#include "OpencvImageArithNode.h"
#include "OpencvMorphNode.h"
#include "OpencvEdgeNode.h"
#include "OpencvBlobNode.h"
#include "OpencvCaliperNode.h"
#include "ColorConversionNode.h"
#include "OpencvPixelStatsNode.h"
#include "OpencvAngleNode.h"
#include "OpencvFitLineNode.h"
#include "OpencvFitCircleNode.h"
#include "OpencvQrNode.h"
#include "OpencvClassifyNode.h"
#include "OpencvDefectNode.h"
#include "OpencvFeatureMatchNode.h"
#include "ZxingBarcodeNode.h"
#include "TesseractOcrNode.h"
#include "DeepOcrNode.h"
#include "DnnInferNode.h"
#include "DnnDetectNode.h"
#include "DnnSegmentNode.h"
#include "AnomalyDetectNode.h"
#include "ObjectCountingNode.h"
#include "OpencvTrainClassifierNode.h"
#include "OpencvCalibNode.h"
#include "OpencvTrackNode.h"
#include "FeatureSearchNode.h"
#include "DataObject.h"
#include "OutputImageNode.h"
#include "ImageSaveQueue.h"
#include "SavedImageLedger.h"
#include <QDirIterator>
#include <QRegularExpression>
#include <QStorageInfo>
#include "ModelCache.h"
#include "ImageFileIO.h"
#include "NodeRegistry.h"
#include "ChannelSplitNode.h"
#include "ChannelMergeNode.h"
#include "ImageDisplayController.h"   // 判 NG 时叠加层改红的腿
#include "FlowExecutor.h"
#include "FlowExecutorToken.h"
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QFileInfo>
#include <QFile>
#include <opencv2/imgcodecs.hpp>
#include <QFormLayout>
#include <QLabel>
#include <QScopedPointer>
#include <QWidget>
#include "BlurNode.h"
#include "DelayNode.h"
#include "DistanceNode.h"
#include "SortNode.h"
#include "CounterNode.h"
#include "FilterNode.h"
#include "MedianFilterNode.h"
#include "SharpenNode.h"
#include "ContrastStretchNode.h"
#include "HistogramEqualizeNode.h"
#include "GrayStretchNode.h"
#include "ResizeNode.h"
#include "ImageSubNode.h"
#include "ImageDivNode.h"
#include <QElapsedTimer>
#include <QMetaType>
#include "TranslateImageNode.h"
#include "MirrorNode.h"
#include "OpencvRotateNode.h"
#include "FormulaNode.h"
#include "ScriptNode.h"
#include "MvsImageSourceNode.h"
#include "DataObject.h"
#include "OpencvUtil.h"
#include "Port.h"
#include "PortConnectivity.h"
#include "ShapeBinding.h"
#include <QTemporaryDir>
#include <QImage>
#include <opencv2/imgproc.hpp>

class NodeCoreTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    // 参数管理测试
    void testParamSetGet();
    void testParamDefaultValue();
    void testParamBoundary();

    // 序列化测试
    void testSerializeDeserialize();
    void testFormulaSerialize();

    // 端口测试
    void testPortCreation();
    void testPortConnection();
    void testHalconArithmeticFamily();
    void testShapeBindingFollowsRoiShapeContract();
    void testConfigParamDeclaredAndTracked();
    void testStringEnumValuesSurviveLegacyLoad();
    void testScriptConfigurationContract();
    void testScriptJsonParamsTakePrecedenceAndLegacyTopLevel();
    void testLegacyEnumIndexDrivesHandwrittenPanels();

    // 算子功能测试
    void testThresholdBasic();
    void testThresholdVmModesAndRoi();
    void testThresholdResultDisplaySpec();
    void algorithmContractFixture();   // OP-005：算法真值与缺输入失败夹具
    void testGenericResultJudgment();
    void testMorphVmParamsAndRoi();
    void testMorphResultDisplaySpec();
    void testFilterVmParamsAndRoi();
    void testEnhanceVmParamsAndRoi();
    void testNormalizeAndResizeVmParams();
    void testResizeNearestAndAreaTruth();   // OP-051
    void testAffineVmParams();
    void testBlobThresholdVmModes();
    void testBlobShapeFilters();
    void testBlobSortAndJudgment();
    void testBlobShapeMetricsVm();
    void testBlobFastMomentsMatchesOpenCv();
    void testVmRegressionGuards();
    void testBlobVmOutputAndBoundary();
    void testBlobResultDisplaySpec();
    void testRemainingResultDisplaySpecs();
    void testCaliperVmParams();
    void testCaliperScoring();
    void testCaliperPositionScoringAndResults();
    void testCaliperProjectionDirection();
    void testCaliperParamVisibility();
    void testCaliperBlurEdge();
    void testResultNgRoundStartReset();
    void testCustomProcessRoundReasonInvalidation();
    void testCustomExecuteStillJudged();
    void testCaliperAcquisitionSortOrder();
    void testResultStateSnapshot();
    void testCaliperPairSelection();
    void testCaliperJudgment();
    void testStabilityGuards();
    void testRuntimeParamNormalization();
    void testAtomicNodeFlagsSerialization();
    void testCropBasic();
    void testRotateNearestNeighborTruth();   // OP-051
    void testRotateBilinearTruth();   // OP-051
    void testImageFailureReasonsAndClampedRoiEcho();   // Y2
    void testCropExactPixelsAndFailureCleanup();   // OP-051
    void testDnnFailureFieldsDoNotStale();             // AA2
    void testImageArithDivByZero();
    void testImageArithSecondImageSlot();      // Y1
    void testImageArithFailureReasons();       // Y1
    void testMedianFilterRejectsNon8Bit();     // Y1
    void testFormulaEvaluation();
    void testImageReadAddSingleLocalFile();
    void testMvsLocalReadBehavior();
    void testMvsImageSourceStateCleanupContract();
    void testMvsLocalImageJsonRelPath();
    void testMvsSetFilePathSwitchesToLocalMode();
    void testImageFileWriteFailureKeepsOldFile();
    void testOutputImageSaveConditions();
    void testOutputImageSequenceContinues();
    void testOutputImageDiskPolicy();
    void testSavedImageLedgerOnlyRemovesOwnFiles();
    void testMvsPixelFormatMapping();
    void testHardwareWaitHoldsUntilFrameOrStop();
    void testMvsProductionFrameMapping();
    void testMvsProductionFrameZeroCopyWrap();
    void testMvsFlowModeTriggerSync();
    void testMvsFollowFlowModeCompatibility();
    void testMvsCallbackIngressQueue();
    void testChannelSplitAndMergeRoundtrip();
    void testFailedRoundClearsStaleModuleStatus();
    void testOutputImageSavesByRule();
    void testOutputImagePercentNExpands();    // P10：%n 必须展开为序号，不得留下字面量
    void testImageFrameCarriesFrameInfo();    // WS-21：帧信息跟着图像走 + 存图 %f 展开帧号
    void testNodesDoNotModifyInputImage();    // WS-20：逐个算子确认没有改写输入图
    void testImageFilesSupportChinesePath();  // 中文目录/文件名：真实落点正确且读得回来
    void testFitRoiBoundary_data();
    void testFitRoiBoundary();
    void testFitFailureClearsResults_data();
    void testFitFailureClearsResults();

private:
    void compareParams(HalconNode *node1, HalconNode *node2, const QStringList &excludeKeys = {});
};

void NodeCoreTest::initTestCase()
{
    // 测试开始前的初始化
}

void NodeCoreTest::cleanupTestCase()
{
    // 测试结束后的清理
}

void NodeCoreTest::testParamSetGet()
{
    OpencvThresholdNode node;
    node.init();

    // 测试 setParam/getParam
    node.setParam(QStringLiteral("binaryType"), 1);
    QCOMPARE(node.getParam(QStringLiteral("binaryType")).toInt(), 1);

    node.setParam(QStringLiteral("lowThreshold"), 200);
    QCOMPARE(node.getParam(QStringLiteral("lowThreshold")).toInt(), 200);

    // 测试字符串参数
    OpencvImageArithNode arithNode;
    arithNode.init();
    arithNode.setParam(QStringLiteral("op"), 2);  // 乘法
    QCOMPARE(arithNode.getParam(QStringLiteral("op")).toInt(), 2);
}

void NodeCoreTest::testParamDefaultValue()
{
    OpencvThresholdNode node;
    node.init();

    // 验证默认值（对齐 VM 图像二值化：默认均值二值化，低阈值 100）
    QCOMPARE(node.getParam(QStringLiteral("binaryType")).toInt(), 1);
    QCOMPARE(node.getParam(QStringLiteral("lowThreshold")).toInt(), 100);
}

void NodeCoreTest::testParamBoundary()
{
    OpencvThresholdNode node;
    node.init();

    // 测试边界值
    node.setParam(QStringLiteral("lowThreshold"), 0);
    QCOMPARE(node.getParam(QStringLiteral("lowThreshold")).toInt(), 0);

    node.setParam(QStringLiteral("lowThreshold"), 255);
    QCOMPARE(node.getParam(QStringLiteral("lowThreshold")).toInt(), 255);

    // 测试越界值（应被钳制）
    node.setParam(QStringLiteral("lowThreshold"), -10);
    QVERIFY(node.getParam(QStringLiteral("lowThreshold")).toInt() >= 0);

    node.setParam(QStringLiteral("lowThreshold"), 300);
    QVERIFY(node.getParam(QStringLiteral("lowThreshold")).toInt() <= 255);
}

void NodeCoreTest::compareParams(HalconNode *node1, HalconNode *node2, const QStringList &excludeKeys)
{
    QJsonObject json1 = node1->toJson();
    QJsonObject json2 = node2->toJson();

    QJsonObject params1 = json1["params"].toObject();
    QJsonObject params2 = json2["params"].toObject();

    for (auto it = params1.constBegin(); it != params1.constEnd(); ++it) {
        if (excludeKeys.contains(it.key())) continue;
        QVERIFY2(params2.contains(it.key()),
                 qPrintable(QString("Missing key: %1").arg(it.key())));
        QCOMPARE(params2[it.key()], it.value());
    }
}

void NodeCoreTest::testSerializeDeserialize()
{
    // 创建节点并设置参数
    OpencvThresholdNode node1;
    node1.init();
    node1.setParam(QStringLiteral("binaryType"), 0);
    node1.setParam(QStringLiteral("lowThreshold"), 200);
    node1.setPosition(QPointF(100, 200));

    // 序列化
    QJsonObject json = node1.toJson();
    QVERIFY(!json.isEmpty());
    QVERIFY(json.contains("params"));
    QVERIFY(json.contains("position"));

    // 创建新节点并反序列化
    OpencvThresholdNode node2;
    node2.init();
    node2.fromJson(json);

    // 验证参数一致
    QCOMPARE(node2.getParam(QStringLiteral("binaryType")).toInt(), 0);
    QCOMPARE(node2.getParam(QStringLiteral("lowThreshold")).toInt(), 200);
    QCOMPARE(node2.position().x(), 100.0);
    QCOMPARE(node2.position().y(), 200.0);
}

void NodeCoreTest::testFormulaSerialize()
{
    // 测试 FormulaNode 的序列化
    FormulaNode node1;
    node1.init();
    node1.setParam(QStringLiteral("expression"), QStringLiteral("(p0 + p1) * 2"));

    QJsonObject json = node1.toJson();
    QVERIFY(json.contains("expression"));
    QCOMPARE(json["expression"].toString(), QStringLiteral("(p0 + p1) * 2"));

    FormulaNode node2;
    node2.init();
    node2.fromJson(json);
    QCOMPARE(node2.getParam(QStringLiteral("expression")).toString(),
             QStringLiteral("(p0 + p1) * 2"));
}

void NodeCoreTest::testPortCreation()
{
    OpencvThresholdNode node;
    node.init();

    // 验证端口数量（B1 统一输出：二值图/前景像素数已折叠进同一端口，不再是 3 个红点）
    QCOMPARE(node.inputPorts().size(), 1);   // 图像输入
    QCOMPARE(node.outputPorts().size(), 1);  // 唯一「输出」：图像 + 子结果

    // 验证端口类型：聚合端口对下游一视同仁（Any），承诺图像与否记在声明类型上
    QCOMPARE(node.inputPorts()[0]->dataType(), PortDataType::Image);
    QCOMPARE(node.outputPorts()[0]->dataType(), PortDataType::Any);
    QCOMPARE(node.logicalOutputs().size(), 2);   // 二值图 + 前景像素数
    QCOMPARE(node.logicalOutputs().at(0).first, QStringLiteral("二值图"));
    QCOMPARE(node.logicalOutputs().at(1).first, QStringLiteral("前景像素数"));
}

void NodeCoreTest::testPortConnection()
{
    OpencvThresholdNode node1;
    node1.init();

    OpencvCropNode node2;
    node2.init();

    // 验证端口可以连接
    Port *outputPort = node1.outputPorts()[0];
    Port *inputPort = node2.inputPorts()[0];

    QVERIFY(outputPort->type() == Port::OUTPUT);
    QVERIFY(inputPort->type() == Port::INPUT);
    // 端口兼容性判定已收敛到 PortConnectivity（Port 上不再有 isCompatibleWith）
    QVERIFY(PortConnectivity::canConnectPorts(outputPort, inputPort));

    // 同节点的输出与输入不允许互连
    Port *selfInput = node1.inputPorts().isEmpty() ? nullptr : node1.inputPorts()[0];
    if (selfInput)
        QVERIFY(!PortConnectivity::canConnectPorts(outputPort, selfInput));

    // 方向反置与空端口必须拒绝（类型相同也不放行）。
    QVERIFY(!PortConnectivity::canConnectPorts(inputPort, outputPort));
    QVERIFY(!PortConnectivity::canConnectPorts(nullptr, inputPort));
    QVERIFY(!PortConnectivity::canConnectPorts(outputPort, nullptr));

    // 类型矩阵：Any/Unknown 是显式通配，其余必须严格相等（不能因“都是非图像”而放行）。
    QVERIFY(portTypesWireCompatible(PortDataType::Image, PortDataType::Image));
    QVERIFY(!portTypesWireCompatible(PortDataType::Image, PortDataType::Number));
    QVERIFY(!portTypesWireCompatible(PortDataType::Number, PortDataType::String));
    QVERIFY(portTypesWireCompatible(PortDataType::Any, PortDataType::Number));
    QVERIFY(portTypesWireCompatible(PortDataType::Number, PortDataType::Any));
    QVERIFY(portTypesWireCompatible(PortDataType::Unknown, PortDataType::Image));
    QVERIFY(portTypesWireCompatible(PortDataType::Image, PortDataType::Unknown));
}

void NodeCoreTest::testHalconArithmeticFamily()
{
    auto gray = [](int v) { return cv::Mat(8, 8, CV_8UC1, cv::Scalar(v)); };
    auto secondInput = [](int v) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setImage(OpencvUtil::matToImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(v))));
        return obj;
    };

    // 减法：主图 - 第二图，8 位无符号饱和（不是绝对差，也不是回绕）。
    {
        ImageSubNode node;
        node.init();
        node.setInputImage(OpencvUtil::matToImage(gray(200)));
        node.setInputData(1, secondInput(50));
        node.run(false);
        const ImageFrame out(node.getOutputImage());
        QVERIFY(out.IsInitialized());
        QCOMPARE(int(OpencvUtil::imageToMat(out).at<uchar>(0, 0)), 150);
    }
    {
        ImageSubNode node;
        node.init();
        node.setInputImage(OpencvUtil::matToImage(gray(50)));
        node.setInputData(1, secondInput(200));
        node.run(false);
        const ImageFrame out(node.getOutputImage());
        QVERIFY(out.IsInitialized());
        QCOMPARE(int(OpencvUtil::imageToMat(out).at<uchar>(0, 0)), 0);   // 饱和到 0
    }

    // 除法：第二图为 0 时按 1 处理，不产生除零；正常值精确整除。
    {
        ImageDivNode node;
        node.init();
        node.setInputImage(OpencvUtil::matToImage(gray(100)));
        node.setInputData(1, secondInput(0));
        node.run(false);
        const ImageFrame out(node.getOutputImage());
        QVERIFY(out.IsInitialized());
        QCOMPARE(int(OpencvUtil::imageToMat(out).at<uchar>(0, 0)), 100);
    }
    {
        ImageDivNode node;
        node.init();
        node.setInputImage(OpencvUtil::matToImage(gray(100)));
        node.setInputData(1, secondInput(4));
        node.run(false);
        const ImageFrame out(node.getOutputImage());
        QVERIFY(out.IsInitialized());
        QCOMPARE(int(OpencvUtil::imageToMat(out).at<uchar>(0, 0)), 25);
    }

    // 标量除数下限 0.0001：设 0 会被归一化到下限，故 run() 里的 qFuzzyIsNull 失败分支
    // 经公开接口不可达，只是防御。这里锁定归一化本身。
    {
        ImageDivNode node;
        node.init();
        node.setParam(QStringLiteral("value"), 0.0);
        QCOMPARE(node.getParam(QStringLiteral("value")).toDouble(), 0.0001);
    }
}

void NodeCoreTest::testShapeBindingFollowsRoiShapeContract()
{
    // RoiShape 契约：RotatedRect 的中心、Rect 的左上都在 p1（不是 points）。
    ShapeBinding rotated;
    rotated.shape.type = RoiType::RotatedRect;
    rotated.shape.p1 = QPointF(30.0, 40.0);
    rotated.shape.width = 10.0;
    rotated.shape.height = 6.0;
    rotated.shape.angleDeg = 15.0;
    rotated.slotList = {ShapeBinding::CenterCol, ShapeBinding::CenterRow, ShapeBinding::Width,
                     ShapeBinding::Height, ShapeBinding::Angle};
    rotated.paramsNames = {QStringLiteral("cx"), QStringLiteral("cy"), QStringLiteral("w"),
                           QStringLiteral("h"), QStringLiteral("a")};
    QMap<QString, QVariant> params;
    rotated.setParamSink = [&params](const QString &k, const QVariant &v) { params[k] = v; };
    rotated.getParamSink = [&params](const QString &k) { return params.value(k); };
    rotated.syncToParams();
    QCOMPARE(params.value(QStringLiteral("cx")).toDouble(), 30.0);
    QCOMPARE(params.value(QStringLiteral("cy")).toDouble(), 40.0);
    QCOMPARE(params.value(QStringLiteral("w")).toDouble(), 10.0);
    QCOMPARE(params.value(QStringLiteral("h")).toDouble(), 6.0);
    QCOMPARE(params.value(QStringLiteral("a")).toDouble(), 15.0);

    params[QStringLiteral("cx")] = 55.0;
    params[QStringLiteral("cy")] = 66.0;
    rotated.onParamChanged(QStringLiteral("cx"));
    rotated.onParamChanged(QStringLiteral("cy"));
    QCOMPARE(rotated.shape.p1.x(), 55.0);
    QCOMPARE(rotated.shape.p1.y(), 66.0);
    QVERIFY(rotated.shape.points.isEmpty());   // 不得为写入中心而伪造多边形点

    ShapeBinding rect;
    rect.shape.type = RoiType::Rect;
    rect.shape.p1 = QPointF(5.0, 7.0);
    rect.slotList = {ShapeBinding::Left, ShapeBinding::Top};
    rect.paramsNames = {QStringLiteral("left"), QStringLiteral("top")};
    QMap<QString, QVariant> rectParams;
    rect.setParamSink = [&rectParams](const QString &k, const QVariant &v) { rectParams[k] = v; };
    rect.syncToParams();
    QCOMPARE(rectParams.value(QStringLiteral("left")).toDouble(), 5.0);
    QCOMPARE(rectParams.value(QStringLiteral("top")).toDouble(), 7.0);
}

void NodeCoreTest::testConfigParamDeclaredAndTracked()
{
    // 配置参数必须有 spec：否则自动面板看不到它，改值也不推进配置版本（OP-033）。
    ColorConversionNode node;
    node.init();
    bool declared = false;
    for (const ParamSpec &spec : node.descriptor().params) {
        if (spec.name != QStringLiteral("conversionType"))
            continue;
        declared = true;
        QCOMPARE(spec.type, ParamType::Enum);
        QCOMPARE(spec.enumValues.size(), 6);
    }
    QVERIFY2(declared, "转换类型必须出现在描述契约里");

    const quint64 before = ThreadSafeParams::configurationRevision(node.paramCore());
    node.setParam(QStringLiteral("conversionType"), 1);
    QVERIFY2(ThreadSafeParams::configurationRevision(node.paramCore()) > before,
             "改配置参数必须推进配置修订号");

    // DelayNode 的手写面板保留，但 delayMs 必须进入同一份配置契约。
    DelayNode delay;
    delay.init();
    const quint64 delayBefore = ThreadSafeParams::configurationRevision(delay.paramCore());
    delay.setParam(QStringLiteral("delayMs"), 25);
    QVERIFY(ThreadSafeParams::configurationRevision(delay.paramCore()) > delayBefore);
    QWidget *panel = delay.createParamPanel();
    QVERIFY(panel);
    auto *spin = panel->findChild<QSpinBox *>(QStringLiteral("delayMs"));
    QVERIFY(spin);
    delay.setParam(QStringLiteral("delayMs"), 40);
    delay.updateParamPanel(panel);
    QCOMPARE(spin->value(), 40);
    delete panel;

    // DistanceNode 的四个坐标进入版本与描述，旧控件改名后仍能刷新。
    DistanceNode distance;
    distance.init();
    const quint64 distanceBefore = ThreadSafeParams::configurationRevision(distance.paramCore());
    distance.setParam(QStringLiteral("row2"), 123.0);
    QVERIFY(ThreadSafeParams::configurationRevision(distance.paramCore()) > distanceBefore);
    QWidget *distancePanel = distance.createParamPanel();
    QVERIFY(distancePanel);
    distance.setParam(QStringLiteral("row2"), 256.0);
    distance.updateParamPanel(distancePanel);
    auto *row2 = distancePanel->findChild<QDoubleSpinBox *>(QStringLiteral("row2"));
    QVERIFY(row2);
    QCOMPARE(row2->value(), 256.0);
    delete distancePanel;
}

void NodeCoreTest::testStringEnumValuesSurviveLegacyLoad()
{
    SortNode sort;
    sort.init();
    QJsonObject legacySortParams;
    legacySortParams.insert(QStringLiteral("order"), QStringLiteral("desc"));
    QJsonObject legacySort;
    legacySort.insert(QStringLiteral("params"), legacySortParams);
    sort.fromJson(legacySort);
    QCOMPARE(sort.getParam(QStringLiteral("order")).toString(), QStringLiteral("desc"));
    sort.setParam(QStringLiteral("order"), 0);   // 旧索引输入仍映射到显式值
    QCOMPARE(sort.getParam(QStringLiteral("order")).toString(), QStringLiteral("asc"));

    CounterNode counter;
    counter.init();
    QJsonObject legacyCounterParams;
    legacyCounterParams.insert(QStringLiteral("conditionMode"), QStringLiteral("number"));
    legacyCounterParams.insert(QStringLiteral("threshold"), 12.5);
    QJsonObject legacyCounter;
    legacyCounter.insert(QStringLiteral("params"), legacyCounterParams);
    counter.fromJson(legacyCounter);
    QCOMPARE(counter.getParam(QStringLiteral("conditionMode")).toString(),
             QStringLiteral("number"));
    QCOMPARE(counter.getParam(QStringLiteral("threshold")).toDouble(), 12.5);
    counter.setParam(QStringLiteral("conditionMode"), 0);
    QCOMPARE(counter.getParam(QStringLiteral("conditionMode")).toString(),
             QStringLiteral("bool"));

    FilterNode filter;
    filter.init();
    QJsonObject legacyFilterParams;
    legacyFilterParams.insert(QStringLiteral("operator"), QStringLiteral("!="));
    legacyFilterParams.insert(QStringLiteral("threshold"), 3.5);
    QJsonObject legacyFilter;
    legacyFilter.insert(QStringLiteral("params"), legacyFilterParams);
    filter.fromJson(legacyFilter);
    QCOMPARE(filter.getParam(QStringLiteral("operator")).toString(), QStringLiteral("!="));
    QCOMPARE(filter.getParam(QStringLiteral("threshold")).toDouble(), 3.5);
    filter.setParam(QStringLiteral("operator"), 5);   // 旧索引 5 = "<"
    QCOMPARE(filter.getParam(QStringLiteral("operator")).toString(), QStringLiteral("<"));

    // 恢复默认也必须把旧式索引默认值归一化为显式存储值，不能留下混合表示。
    for (const ParamSpec &spec : filter.paramSpecs()) {
        if (spec.name == QStringLiteral("operator")) {
            ParamSpec legacyDefault = spec;
            legacyDefault.defaultValue = 1;   // "<="
            filter.registerParam(legacyDefault);
            break;
        }
    }
    filter.setParam(QStringLiteral("operator"), QStringLiteral(">"));
    QVERIFY(filter.restoreDefaultParams() >= 1);
    QCOMPARE(filter.getParam(QStringLiteral("operator")).toString(), QStringLiteral("<="));
}

void NodeCoreTest::testScriptConfigurationContract()
{
    ScriptNode node;
    node.init();

    const ParamSpec *languageSpec = nullptr;
    const ParamSpec *contentSpec = nullptr;
    for (const ParamSpec &spec : node.paramSpecs()) {
        if (spec.name == QStringLiteral("language")) languageSpec = &spec;
        if (spec.name == QStringLiteral("scriptContent")) contentSpec = &spec;
    }
    QVERIFY2(languageSpec, "language 必须进入参数描述与配置修订");
    QVERIFY2(contentSpec, "scriptContent 必须进入参数描述与配置修订");
    QCOMPARE(languageSpec->type, ParamType::String);
    QCOMPARE(contentSpec->type, ParamType::MultiLine);

    const quint64 revisionBefore = ThreadSafeParams::configurationRevision(node.paramCore());
    node.setParam(QStringLiteral("language"), QStringLiteral("Lua"));
    node.setParam(QStringLiteral("scriptContent"), QStringLiteral("print('contract')"));
    QVERIFY(ThreadSafeParams::configurationRevision(node.paramCore()) > revisionBefore);

    QWidget *panel = node.createParamPanel();
    QVERIFY(panel);
    auto *language = panel->findChild<QLineEdit *>(QStringLiteral("language"));
    auto *content = panel->findChild<QPlainTextEdit *>(QStringLiteral("scriptContent"));
    QVERIFY(language);
    QVERIFY(content);
    QVERIFY2(language->completer(), "language 应提供 Python/Lua 补全候选");
    QCOMPARE(language->text(), QStringLiteral("Lua"));
    QCOMPARE(content->toPlainText(), QStringLiteral("print('contract')"));
    node.setParam(QStringLiteral("language"), QStringLiteral("Python"));
    node.setParam(QStringLiteral("scriptContent"), QStringLiteral("print('refreshed')"));
    node.updateParamPanel(panel);
    QCOMPARE(language->text(), QStringLiteral("Python"));
    QCOMPARE(content->toPlainText(), QStringLiteral("print('refreshed')"));
    // 控件写回必须直达参数表；未知语言原样保留，交给执行期拒绝。
    language->setText(QStringLiteral("FutureLanguage"));
    QCOMPARE(node.getParam(QStringLiteral("language")).toString(),
             QStringLiteral("FutureLanguage"));
    delete panel;

    // 未知语言是无效执行配置，必须原样保留并由安全策略/执行器拒绝，
    // 不能借枚举归一化静默改成 Python 后执行另一段代码。
    node.setParam(QStringLiteral("language"), QStringLiteral("FutureLanguage"));
    QCOMPARE(node.getParam(QStringLiteral("language")).toString(),
             QStringLiteral("FutureLanguage"));
}

void NodeCoreTest::testScriptJsonParamsTakePrecedenceAndLegacyTopLevel()
{
    ScriptNode node;
    node.init();

    QJsonObject params;
    params.insert(QStringLiteral("language"), QStringLiteral("Lua"));
    params.insert(QStringLiteral("scriptContent"), QStringLiteral("-- from params"));
    params.insert(QStringLiteral("scriptArgs"), QJsonArray{QStringLiteral("one")});
    QJsonObject current;
    current.insert(QStringLiteral("params"), params);
    // 新格式的 params 是唯一来源；旧顶层镜像即使存在也不能覆盖它。
    current.insert(QStringLiteral("language"), QStringLiteral("Python"));
    current.insert(QStringLiteral("scriptContent"), QStringLiteral("top-level stale"));
    node.fromJson(current);
    QCOMPARE(node.getParam(QStringLiteral("language")).toString(), QStringLiteral("Lua"));
    QCOMPARE(node.getParam(QStringLiteral("scriptContent")).toString(),
             QStringLiteral("-- from params"));
    QCOMPARE(node.getParam(QStringLiteral("scriptArgs")).toStringList(),
             QStringList{QStringLiteral("one")});

    QJsonObject legacy;
    legacy.insert(QStringLiteral("language"), QStringLiteral("Lua"));
    legacy.insert(QStringLiteral("scriptContent"), QStringLiteral("-- legacy top-level"));
    legacy.insert(QStringLiteral("scriptArgs"), QJsonArray{QStringLiteral("legacy")});
    node.fromJson(legacy);
    QCOMPARE(node.getParam(QStringLiteral("language")).toString(), QStringLiteral("Lua"));
    QCOMPARE(node.getParam(QStringLiteral("scriptContent")).toString(),
             QStringLiteral("-- legacy top-level"));
    QCOMPARE(node.getParam(QStringLiteral("scriptArgs")).toStringList(),
             QStringList{QStringLiteral("legacy")});

    // 旧实现对三个顶层键都是无条件读取；缺键会清空，而不是保留 init 默认值。
    node.fromJson(QJsonObject());
    QVERIFY(node.getParam(QStringLiteral("language")).toString().isEmpty());
    QVERIFY(node.getParam(QStringLiteral("scriptContent")).toString().isEmpty());
    QVERIFY(node.getParam(QStringLiteral("scriptArgs")).toStringList().isEmpty());
}

void NodeCoreTest::testLegacyEnumIndexDrivesHandwrittenPanels()
{
    // 派生探针只暴露基类已有的“绕过归一化写表”测试路径，不扩大生产 public API。
    class SortProbe : public SortNode {
    public:
        using SortNode::setParamDirect;
    };
    class CounterProbe : public CounterNode {
    public:
        using CounterNode::setParamDirect;
    };
    class FilterProbe : public FilterNode {
    public:
        using FilterNode::setParamDirect;
    };

    // 直接写表绕过 setParam 时，创建面板与后续刷新都必须识别旧 int 索引。
    SortProbe sort;
    sort.init();
    sort.setParamDirect(QStringLiteral("order"), 1);
    QWidget *sortPanel = sort.createParamPanel();
    QVERIFY(sortPanel);
    auto *sortCombo = sortPanel->findChild<QComboBox *>(QStringLiteral("order"));
    QVERIFY(sortCombo);
    QCOMPARE(sortCombo->currentIndex(), 1);
    sort.setParamDirect(QStringLiteral("order"), 0);
    sort.updateParamPanel(sortPanel);
    QCOMPARE(sortCombo->currentIndex(), 0);
    delete sortPanel;

    CounterProbe counter;
    counter.init();
    counter.setParamDirect(QStringLiteral("conditionMode"), 1);
    QWidget *counterPanel = counter.createParamPanel();
    QVERIFY(counterPanel);
    auto *modeCombo = counterPanel->findChild<QComboBox *>(QStringLiteral("conditionMode"));
    QVERIFY(modeCombo);
    QCOMPARE(modeCombo->currentIndex(), 1);
    delete counterPanel;

    FilterProbe filter;
    filter.init();
    filter.setParamDirect(QStringLiteral("operator"), 3);
    QWidget *filterPanel = filter.createParamPanel();
    QVERIFY(filterPanel);
    auto *operatorCombo = filterPanel->findChild<QComboBox *>(QStringLiteral("operator"));
    QVERIFY(operatorCombo);
    QCOMPARE(operatorCombo->currentIndex(), 3);   // "!="
    auto *threshold = filterPanel->findChild<QDoubleSpinBox *>(QStringLiteral("threshold"));
    QVERIFY(threshold);
    filter.setParam(QStringLiteral("threshold"), 12.5);
    filter.updateParamPanel(filterPanel);
    QCOMPARE(threshold->value(), 12.5);
    delete filterPanel;
}

void NodeCoreTest::testThresholdBasic()
{
    OpencvThresholdNode node;
    node.init();

    // 创建测试图像（零 HALCON：直接构造 ImageFrame）
    const ImageFrame testImg(cv::Mat(100, 100, CV_8UC1, cv::Scalar(0)));

    // 设置输入
    node.setInputImage(testImg);
    node.setParam(QStringLiteral("binaryType"), 0);  // 硬阈值
    node.setParam(QStringLiteral("lowThreshold"), 128);

    // 执行（注意：run 方法需要输入图像）
    // 由于 HALCON 环境限制，这里只验证参数设置
    QCOMPARE(node.getParam(QStringLiteral("binaryType")).toInt(), 0);
    QCOMPARE(node.getParam(QStringLiteral("lowThreshold")).toInt(), 128);
}

// VM 图像二值化口径：五种类型都能出图；ROI 外按「黑色/原图」处理。
void NodeCoreTest::testThresholdVmModesAndRoi()
{
    OpencvThresholdNode node;
    node.init();
    node.setParam(QStringLiteral("nonRoiProcess"), 0);

    auto runOn = [&node](const cv::Mat &gray) -> cv::Mat {
        node.setInputImage(OpencvUtil::matToImage(gray));
        node.run(false);
        Q_ASSERT(node.getParam(QStringLiteral("moduleStatus")).toBool());
        auto out = node.getOutputData(1);
        Q_ASSERT(out && out->getImage().IsInitialized());
        return OpencvUtil::imageToMat(out->getImage());
    };

    // ① 硬阈值：低<高，区间内置 255
    {
        cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(10, 10, 40, 40), cv::Scalar(210), cv::FILLED);
        node.setParam(QStringLiteral("binaryType"), 0);
        node.setParam(QStringLiteral("lowThreshold"), 100);
        node.setParam(QStringLiteral("highThreshold"), 255);
        cv::Mat out = runOn(img);
        QCOMPARE(int(out.at<uchar>(20, 20)), 255);
        QCOMPARE(int(out.at<uchar>(5, 5)), 0);
        QCOMPARE(node.getParam(QStringLiteral("foregroundPixels")).toInt(), 40 * 40);
    }

    // ② 硬阈值：低>高，区间外置 255（VM 帮助原文）
    {
        cv::Mat img(60, 60, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(10, 10, 20, 20), cv::Scalar(100), cv::FILLED);
        cv::rectangle(img, cv::Rect(35, 35, 20, 20), cv::Scalar(200), cv::FILLED);
        node.setParam(QStringLiteral("lowThreshold"), 200);
        node.setParam(QStringLiteral("highThreshold"), 50);
        cv::Mat out = runOn(img);
        QCOMPARE(int(out.at<uchar>(2, 2)), 255);      // 0 在区间外 → 目标
        QCOMPARE(int(out.at<uchar>(15, 15)), 0);      // 100 在区间内 → 背景
        QCOMPARE(int(out.at<uchar>(40, 40)), 0);      // 200 在区间内 → 背景
    }

    // ③ 均值二值化：小块亮区相对局部均值更高 → 目标
    {
        cv::Mat img(100, 100, CV_8U, cv::Scalar(50));
        cv::rectangle(img, cv::Rect(40, 40, 20, 20), cv::Scalar(200), cv::FILLED);
        node.setParam(QStringLiteral("binaryType"), 1);
        node.setParam(QStringLiteral("kernelWidth"), 31);
        node.setParam(QStringLiteral("kernelHeight"), 31);
        node.setParam(QStringLiteral("compareType"), 0);   // 大于等于
        node.setParam(QStringLiteral("thresholdOffset"), 20);
        cv::Mat out = runOn(img);
        QCOMPARE(int(out.at<uchar>(50, 50)), 255);
        QCOMPARE(int(out.at<uchar>(10, 10)), 0);
    }

    // ④ 高斯二值化：小块亮区相对高斯背景更高 → 目标
    {
        cv::Mat img(100, 100, CV_8U, cv::Scalar(50));
        cv::rectangle(img, cv::Rect(47, 47, 5, 5), cv::Scalar(200), cv::FILLED);
        node.setParam(QStringLiteral("binaryType"), 2);
        node.setParam(QStringLiteral("gaussKernelSize"), 31);
        node.setParam(QStringLiteral("gaussSigma"), 10.0);
        cv::Mat out = runOn(img);
        QCOMPARE(int(out.at<uchar>(49, 49)), 255);
        QCOMPARE(int(out.at<uchar>(10, 10)), 0);
    }

    // ⑤ Sauvola：小块暗目标应被检出（大块均匀暗区的内部阈值会低于其灰度，属算法特性）
    {
        cv::Mat img(100, 100, CV_8U, cv::Scalar(200));
        cv::rectangle(img, cv::Rect(47, 47, 5, 5), cv::Scalar(40), cv::FILLED);
        node.setParam(QStringLiteral("binaryType"), 3);
        node.setParam(QStringLiteral("sauvolaAdjustCoef"), 0.2);
        node.setParam(QStringLiteral("sauvolaRange"), 128.0);
        node.setParam(QStringLiteral("sauvolaSegType"), 0);  // 暗于背景
        node.setParam(QStringLiteral("sauvolaWinWidth"), 15);
        node.setParam(QStringLiteral("sauvolaWinHeight"), 15);
        cv::Mat out = runOn(img);
        QCOMPARE(int(out.at<uchar>(49, 49)), 255);
        QCOMPARE(int(out.at<uchar>(10, 10)), 0);
    }

    // ⑥ 自动（OTSU）：双峰图应分开
    {
        cv::Mat img(80, 80, CV_8U, cv::Scalar(30));
        cv::rectangle(img, cv::Rect(40, 0, 40, 80), cv::Scalar(220), cv::FILLED);
        node.setParam(QStringLiteral("binaryType"), 4);
        cv::Mat out = runOn(img);
        QCOMPARE(int(out.at<uchar>(40, 60)), 255);
        QCOMPARE(int(out.at<uchar>(40, 20)), 0);
    }

    // ⑦ ROI 外处理：原图 / 黑色
    {
        cv::Mat img(60, 60, CV_8U, cv::Scalar(200));
        node.setParam(QStringLiteral("binaryType"), 0);
        node.setParam(QStringLiteral("lowThreshold"), 100);
        node.setParam(QStringLiteral("highThreshold"), 255);
        RoiShape roi;
        roi.type = RoiType::Rect;
        roi.p1 = QPointF(10, 10);
        roi.p2 = QPointF(30, 30);
        node.applyGeometryRoi(roi);

        node.setParam(QStringLiteral("nonRoiProcess"), 1);   // 原图
        cv::Mat out = runOn(img);
        QCOMPARE(int(out.at<uchar>(15, 15)), 255);           // ROI 内：目标
        QCOMPARE(int(out.at<uchar>(2, 2)), 200);             // ROI 外：原图

        node.setParam(QStringLiteral("nonRoiProcess"), 0);   // 黑色
        out = runOn(img);
        QCOMPARE(int(out.at<uchar>(2, 2)), 0);
    }

    // ⑧ 掩膜（白=参与、黑=忽略）：掩膜外按 nonRoiProcess 处理，前景计数只算掩膜内；
    //    清掉掩膜恢复全量。与 allowedMask/applyGrayMask 的工具层真值互补（这里是节点级闭环）。
    {
        OpencvThresholdNode masked;
        masked.init();
        masked.setParam(QStringLiteral("binaryType"), 0);
        masked.setParam(QStringLiteral("lowThreshold"), 100);
        masked.setParam(QStringLiteral("highThreshold"), 255);
        auto runMasked = [&masked](const cv::Mat &gray) -> cv::Mat {
            masked.setInputImage(OpencvUtil::matToImage(gray));
            masked.run(false);
            auto outMasked = masked.getOutputData(1);
            return (outMasked && outMasked->getImage().IsInitialized())
                       ? OpencvUtil::imageToMat(outMasked->getImage())
                       : cv::Mat();
        };

        cv::Mat img(60, 60, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(10, 10, 40, 40), cv::Scalar(210), cv::FILLED);
        QImage mask(60, 60, QImage::Format_Grayscale8);
        mask.fill(255);
        for (int y = 0; y < 60; ++y)
            for (int x = 0; x < 30; ++x)
                mask.scanLine(y)[x] = 0;   // 左半忽略
        masked.setEditMask(mask);

        masked.setParam(QStringLiteral("nonRoiProcess"), 0);   // 掩膜外：黑色
        cv::Mat out = runMasked(img);
        QCOMPARE(int(out.at<uchar>(20, 20)), 0);               // 掩膜黑：不参与 → 黑
        QCOMPARE(int(out.at<uchar>(20, 40)), 255);             // 掩膜白：参与
        QCOMPARE(masked.getParam(QStringLiteral("foregroundPixels")).toInt(), 20 * 40);

        masked.setParam(QStringLiteral("nonRoiProcess"), 1);   // 掩膜外：原图
        out = runMasked(img);
        QCOMPARE(int(out.at<uchar>(20, 20)), 210);

        masked.clearEditMask();
        runMasked(img);
        QCOMPARE(masked.getParam(QStringLiteral("foregroundPixels")).toInt(), 40 * 40);
    }
}

// VM 图像二值化「模块结果」展示口径：耗时 / 模块状态 / 检测区域，配置参数不混入。
void NodeCoreTest::testThresholdResultDisplaySpec()
{
    OpencvThresholdNode node;
    node.init();

    const QVector<NodeResultField> spec = node.resultDisplayFields();
    QCOMPARE(int(spec.size()), 7);
    QCOMPARE(spec.at(0).key, QStringLiteral("elapsedMs"));
    QCOMPARE(spec.at(0).label, QStringLiteral("耗时"));
    QCOMPARE(spec.at(1).key, QStringLiteral("moduleStatus"));
    QCOMPARE(spec.at(1).label, QStringLiteral("模块状态"));
    QCOMPARE(spec.at(2).key, QStringLiteral("roiCenterX"));
    QCOMPARE(spec.at(6).key, QStringLiteral("roiAngle"));
    for (const NodeResultField &f : spec) {
        QVERIFY2(f.key != QStringLiteral("binaryType")
                     && f.key != QStringLiteral("lowThreshold")
                     && f.key != QStringLiteral("roiRectRow")
                     && f.key != QStringLiteral("nonRoiProcess"),
                 qPrintable(QStringLiteral("配置参数混进了模块结果规范：%1").arg(f.key)));
    }

    // 硬阈值 + 矩形 ROI：ROI 内 10×10 白块 = 100 个前景像素；检测区域按连续坐标回显。
    cv::Mat img(100, 100, CV_8UC1, cv::Scalar(0));
    cv::rectangle(img, cv::Rect(30, 40, 10, 10), cv::Scalar(255), cv::FILLED);
    node.setParam(QStringLiteral("binaryType"), 0);
    node.setParam(QStringLiteral("lowThreshold"), 100);
    node.setParam(QStringLiteral("highThreshold"), 255);
    node.setParam(QStringLiteral("roiRectRow"), 30);
    node.setParam(QStringLiteral("roiRectCol"), 20);
    node.setParam(QStringLiteral("roiRectWidth"), 40);
    node.setParam(QStringLiteral("roiRectHeight"), 50);
    node.setInputImage(OpencvUtil::matToImage(img));
    node.run(false);

    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(), "二值化用例执行失败");
    QCOMPARE(node.getParam(QStringLiteral("foregroundPixels")).toInt(), 100);
    QCOMPARE(node.getParam(QStringLiteral("roiCenterX")).toDouble(), 40.0);
    QCOMPARE(node.getParam(QStringLiteral("roiCenterY")).toDouble(), 55.0);
    QCOMPARE(node.getParam(QStringLiteral("roiWidth")).toDouble(), 40.0);
    QCOMPARE(node.getParam(QStringLiteral("roiHeight")).toDouble(), 50.0);
    QCOMPARE(node.getParam(QStringLiteral("roiAngle")).toDouble(), 0.0);
}

// VM「结果显示 → 结果判断」通用条件：AND/OR、结果字段取值、判 NG 保留输出并写原因。
void NodeCoreTest::testGenericResultJudgment()
{
    OpencvPixelStatsNode node;
    node.init();
    cv::Mat img(10, 10, CV_8UC1, cv::Scalar(0));
    img(cv::Rect(5, 0, 5, 10)).setTo(cv::Scalar(255));
    node.setInputImage(OpencvUtil::matToImage(img));
    // process() 从输入端口取图（setInputImage 只服务直接 run() 的用例），补一份端口数据
    auto inputObj = QSharedPointer<DataObject>::create();
    inputObj->setImage(OpencvUtil::matToImage(img));
    node.setInputData(0, inputObj);

    auto condition = [](const QString &param, const QString &op, const QString &value) {
        QJsonObject o;
        o.insert(QStringLiteral("param"), param);
        o.insert(QStringLiteral("op"), op);
        o.insert(QStringLiteral("value"), value);
        return o;
    };
    auto setConditions = [&node](int mode, const QJsonArray &conditions) {
        node.setParam(QStringLiteral("resJudgeMode"), mode);
        node.setParam(QStringLiteral("resJudgeConditions"),
                      QJsonDocument(conditions).toJson(QJsonDocument::Compact));
    };

    // ① AND 全部满足 → OK
    QJsonArray pass;
    pass.append(condition(QStringLiteral("minGray"), QStringLiteral(">="), QStringLiteral("0")));
    pass.append(condition(QStringLiteral("maxGray"), QStringLiteral("<="), QStringLiteral("255")));
    setConditions(0, pass);
    QVERIFY2(node.execute(), "AND 条件全部满足时应判 OK");
    QVERIFY(node.getParam(QStringLiteral("moduleStatus")).toBool());
    QVERIFY(node.getParam(QStringLiteral("lastError")).toString().isEmpty());

    // ② AND 一条不满足 → NG，但结果有效（保留输出、写原因）
    QJsonArray fail;
    fail.append(condition(QStringLiteral("maxGray"), QStringLiteral("<="), QStringLiteral("200")));
    setConditions(0, fail);
    QVERIFY2(!node.execute(), "maxGray=255 不满足 <=200，应判 NG");
    QVERIFY(!node.getParam(QStringLiteral("moduleStatus")).toBool());
    QVERIFY2(node.isResultNg(), "结果判断 NG 应保留输出（resultNg）");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("结果判断")),
             qPrintable(QStringLiteral("判红原因缺少结果判断说明：%1")
                            .arg(node.getParam(QStringLiteral("lastError")).toString())));
    QVERIFY2(node.getOutputData(0) != nullptr, "判 NG 但结果有效时输出必须保留");
    QCOMPARE(node.getParam(QStringLiteral("maxGray")).toDouble(), 255.0);

    // ③ OR 任一满足 → OK；全部不满足 → NG
    QJsonArray orPass;
    orPass.append(condition(QStringLiteral("minGray"), QStringLiteral(">="), QStringLiteral("10")));
    orPass.append(condition(QStringLiteral("maxGray"), QStringLiteral(">="), QStringLiteral("250")));
    setConditions(1, orPass);
    QVERIFY2(node.execute(), "OR 任一条件满足时应判 OK");
    QVERIFY2(!node.isResultNg(), "下一轮应复位 resultNg（否则上一轮红色残留）");

    QJsonArray orFail;
    orFail.append(condition(QStringLiteral("minGray"), QStringLiteral(">="), QStringLiteral("10")));
    orFail.append(condition(QStringLiteral("maxGray"), QStringLiteral("<"), QStringLiteral("100")));
    setConditions(1, orFail);
    QVERIFY2(!node.execute(), "OR 全部不满足时应判 NG");
    QVERIFY(node.isResultNg());

    // ④ 清空条件 → 回到节点自身判断（OK）
    node.setParam(QStringLiteral("resJudgeConditions"), QString());
    QVERIFY2(node.execute(), "无通用判断条件时应恢复 OK");

    QString reason;
    // ⑤ 非法 JSON / 顶层非数组：旧实现 return true 静默放行，等于"没有判断"
    node.setParam(QStringLiteral("resJudgeConditions"), QStringLiteral("{broken"));
    reason.clear();
    QVERIFY2(!node.evaluateGenericResultJudgment(&reason),
             "非法 JSON 必须判 NG，不能静默当通过");
    QVERIFY2(reason.contains(QStringLiteral("条件配置格式错误")), qPrintable(reason));

    node.setParam(QStringLiteral("resJudgeConditions"), QStringLiteral("{\"a\":1}"));
    reason.clear();
    QVERIFY2(!node.evaluateGenericResultJudgment(&reason), "顶层非数组应判 NG");
    QVERIFY2(reason.contains(QStringLiteral("顶层不是数组")), qPrintable(reason));

    // ⑥ 坏条件/空字段名：旧实现 continue 跳过，等于该条件恒通过（OR 下尤其危险）
    QJsonArray broken;
    broken.append(QJsonValue(42));
    broken.append(condition(QString(), QStringLiteral(">="), QStringLiteral("0")));
    setConditions(0, broken);
    reason.clear();
    QVERIFY2(!node.evaluateGenericResultJudgment(&reason), "坏条件与空字段名应判 NG");
    QVERIFY2(reason.contains(QStringLiteral("格式错误"))
                 || reason.contains(QStringLiteral("缺少字段名")),
             qPrintable(reason));

    // ⑦ != 空值/空期望：旧实现 !equal 恒 true，产线漏检
    QJsonArray neEmptyExpected;
    neEmptyExpected.append(
        condition(QStringLiteral("minGray"), QStringLiteral("!="), QString()));
    setConditions(0, neEmptyExpected);
    reason.clear();
    QVERIFY2(!node.evaluateGenericResultJudgment(&reason),
             "期望值为空时 != 不应恒通过");
    QVERIFY2(reason.contains(QStringLiteral("缺少可比较的值")), qPrintable(reason));

    // ⑧ 未知运算符不得静默按 == 处理（2026-11-08 复核）：数值分支原先只认
    // >= <= > < !=，其余一律落到 else pass = actual == expected —— 把 contains、
    // 拼错的 "=>"、或空串之外任何值都当成"等于"比较，静默错判且无提示。
    QJsonArray unknownOp;
    unknownOp.append(condition(QStringLiteral("minGray"), QStringLiteral("contains"),
                               QStringLiteral("1")));
    setConditions(0, unknownOp);
    reason.clear();
    QVERIFY2(!node.evaluateGenericResultJudgment(&reason),
             "不支持的运算符必须判 NG，不能静默按 == 比较");
    QVERIFY2(reason.contains(QStringLiteral("不受支持")), qPrintable(reason));

    // ⑨ 空运算符仍按 == 兼容：旧方案里可能存空串，这条改动不能让它回归成判 NG
    QJsonArray emptyOp;
    emptyOp.append(condition(QStringLiteral("minGray"), QString(), QStringLiteral("80")));
    setConditions(0, emptyOp);
    reason.clear();
    node.evaluateGenericResultJudgment(&reason);
    QVERIFY2(!reason.contains(QStringLiteral("不受支持")), qPrintable(reason));

    // J 复核：空 op 的文本分支也须按 == 处理（数值分支早已兼容，文本漏了）
    node.setParam(QStringLiteral("textField"), QStringLiteral("OK"));
    QJsonArray emptyOpText;
    emptyOpText.append(condition(QStringLiteral("textField"), QString(), QStringLiteral("OK")));
    setConditions(0, emptyOpText);
    reason.clear();
    QVERIFY2(node.evaluateGenericResultJudgment(&reason),
             qPrintable(QStringLiteral("空运算符的文本相等应判通过：%1").arg(reason)));

    node.setParam(QStringLiteral("emptyField"), QString());   // valid QVariant，但值为空串
    QJsonArray neEmptyActual;
    neEmptyActual.append(
        condition(QStringLiteral("emptyField"), QStringLiteral("!="), QStringLiteral("abc")));
    setConditions(0, neEmptyActual);
    reason.clear();
    QVERIFY2(!node.evaluateGenericResultJudgment(&reason),
             "实际值为空串时 != 不应恒通过");

    // ⑧ 正常的数值 != 仍应可用（避免修过头）
    QJsonArray neOk;
    neOk.append(condition(QStringLiteral("maxGray"), QStringLiteral("!="), QStringLiteral("1")));
    setConditions(0, neOk);
    reason.clear();
    QVERIFY2(node.evaluateGenericResultJudgment(&reason), "正常的数值 != 仍应通过");

    // ⑨ 框架级公共字段（elapsedMs / roi*）不在节点参数表里，由 NodeBase::execute()
    //    通过 commonResultFields() 注入；判断与结果表快照共用同一份取值。
    QVariantMap common;
    common.insert(QStringLiteral("elapsedMs"), 12.0);
    common.insert(QStringLiteral("roiCenterX"), 30.0);
    QJsonArray commonPass;
    commonPass.append(
        condition(QStringLiteral("elapsedMs"), QStringLiteral("<"), QStringLiteral("1000")));
    commonPass.append(
        condition(QStringLiteral("roiCenterX"), QStringLiteral("=="), QStringLiteral("30")));
    setConditions(0, commonPass);
    QString commonReason;
    QVERIFY2(node.evaluateResultJudgment(common, &commonReason), qPrintable(commonReason));

    QJsonArray commonFail;
    commonFail.append(
        condition(QStringLiteral("elapsedMs"), QStringLiteral(">"), QStringLiteral("1000")));
    setConditions(0, commonFail);
    commonReason.clear();
    QVERIFY2(!node.evaluateResultJudgment(common, &commonReason),
             "公共字段条件不满足时应判 NG");
    QVERIFY2(commonReason.contains(QStringLiteral("耗时"))
                 || commonReason.contains(QStringLiteral("elapsedMs")),
             qPrintable(QStringLiteral("原因里应显示公共字段的中文名：%1").arg(commonReason)));
    QVERIFY2(!commonReason.contains(QStringLiteral("缺少结果字段")),
             "elapsedMs 必须从 commonFields 读到，不能报缺字段");

    node.setParam(QStringLiteral("resJudgeConditions"), QString());
}

// VM 形态学口径：膨胀/腐蚀/开/闭、三种结构元、宽高独立、迭代次数 0 = 不处理；ROI 外保留原图。
void NodeCoreTest::testMorphVmParamsAndRoi()
{
    OpencvMorphNode node;
    node.init();
    QCOMPARE(node.getParam(QStringLiteral("morphType")).toInt(), 1);      // 默认腐蚀
    QCOMPARE(node.getParam(QStringLiteral("morphShape")).toInt(), 0);     // 默认矩形
    QCOMPARE(node.getParam(QStringLiteral("iterations")).toInt(), 1);
    QCOMPARE(node.getParam(QStringLiteral("kernelWidth")).toInt(), 3);
    QCOMPARE(node.getParam(QStringLiteral("kernelHeight")).toInt(), 3);

    auto runOn = [&node](const cv::Mat &gray) -> cv::Mat {
        node.setInputImage(OpencvUtil::matToImage(gray));
        node.run(false);
        Q_ASSERT(node.getParam(QStringLiteral("moduleStatus")).toBool());
        auto out = node.getOutputData(1);
        Q_ASSERT(out && out->getImage().IsInitialized());
        return OpencvUtil::imageToMat(out->getImage());
    };

    // ① 腐蚀：10×10 方块缩成 8×8
    {
        cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(10, 10, 10, 10), cv::Scalar(255), cv::FILLED);
        node.setParam(QStringLiteral("morphType"), 1);
        node.setParam(QStringLiteral("kernelWidth"), 3);
        node.setParam(QStringLiteral("kernelHeight"), 3);
        node.setParam(QStringLiteral("iterations"), 1);
        cv::Mat out = runOn(img);
        QCOMPARE(cv::countNonZero(out), 8 * 8);
        QCOMPARE(int(out.at<uchar>(10, 10)), 0);     // 角点被腐蚀掉
    }

    // ② 膨胀：10×10 方块长成 12×12
    {
        cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(10, 10, 10, 10), cv::Scalar(255), cv::FILLED);
        node.setParam(QStringLiteral("morphType"), 0);
        cv::Mat out = runOn(img);
        QCOMPARE(cv::countNonZero(out), 12 * 12);
        QCOMPARE(int(out.at<uchar>(9, 20)), 255);
    }

    // ③ 宽高独立：7×3 矩形核对 3×3 的结果不同
    {
        cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(20, 20, 20, 20), cv::Scalar(255), cv::FILLED);
        node.setParam(QStringLiteral("morphType"), 1);
        node.setParam(QStringLiteral("kernelWidth"), 7);
        node.setParam(QStringLiteral("kernelHeight"), 3);
        cv::Mat out = runOn(img);
        QCOMPARE(cv::countNonZero(out), 14 * 18);
    }

    // ④ 三种结构元都能跑
    {
        cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(30, 30, 30, 30), cv::Scalar(255), cv::FILLED);
        node.setParam(QStringLiteral("morphType"), 0);
        node.setParam(QStringLiteral("kernelWidth"), 9);
        node.setParam(QStringLiteral("kernelHeight"), 9);
        for (int shape = 0; shape <= 2; ++shape) {
            node.setParam(QStringLiteral("morphShape"), shape);
            cv::Mat out = runOn(img);
            QVERIFY(cv::countNonZero(out) > 0);
        }
    }

    // ⑤ 迭代 0 = 不处理
    {
        cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(10, 10, 30, 30), cv::Scalar(255), cv::FILLED);
        node.setParam(QStringLiteral("morphShape"), 0);
        node.setParam(QStringLiteral("iterations"), 0);
        cv::Mat out = runOn(img);
        cv::Mat diff;
        cv::absdiff(img, out, diff);
        QCOMPARE(cv::countNonZero(diff), 0);
    }

    // ⑥ ROI 外保留原图（ROI 内膨胀，ROI 外仍是原图）
    {
        cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(30, 30, 10, 10), cv::Scalar(255), cv::FILLED);
        node.setParam(QStringLiteral("morphType"), 0);
        node.setParam(QStringLiteral("kernelWidth"), 3);
        node.setParam(QStringLiteral("kernelHeight"), 3);
        node.setParam(QStringLiteral("iterations"), 1);
        RoiShape roi;
        roi.type = RoiType::Rect;
        roi.p1 = QPointF(20, 20);
        roi.p2 = QPointF(40, 40);
        node.applyGeometryRoi(roi);
        cv::Mat out = runOn(img);
        QCOMPARE(int(out.at<uchar>(29, 35)), 255);    // ROI 内膨胀到 29
        QCOMPARE(int(out.at<uchar>(28, 35)), 0);      // ROI 外保留原图（原图是 0）
    }
}

// VM 形态学处理「模块结果」展示口径：耗时 / 模块状态 / 检测区域，配置参数不混入。
void NodeCoreTest::testMorphResultDisplaySpec()
{
    OpencvMorphNode node;
    node.init();

    const QVector<NodeResultField> spec = node.resultDisplayFields();
    QCOMPARE(int(spec.size()), 7);
    QCOMPARE(spec.at(0).key, QStringLiteral("elapsedMs"));
    QCOMPARE(spec.at(1).key, QStringLiteral("moduleStatus"));
    QCOMPARE(spec.at(2).key, QStringLiteral("roiCenterX"));
    QCOMPARE(spec.at(6).key, QStringLiteral("roiAngle"));
    for (const NodeResultField &f : spec) {
        QVERIFY2(f.key != QStringLiteral("morphType")
                     && f.key != QStringLiteral("kernelWidth")
                     && f.key != QStringLiteral("roiRectRow"),
                 qPrintable(QStringLiteral("配置参数混进了模块结果规范：%1").arg(f.key)));
    }

    cv::Mat img(100, 100, CV_8UC1, cv::Scalar(0));
    cv::rectangle(img, cv::Rect(30, 30, 10, 10), cv::Scalar(255), cv::FILLED);
    node.setParam(QStringLiteral("morphType"), 0);
    node.setParam(QStringLiteral("iterations"), 1);
    node.setParam(QStringLiteral("roiRectRow"), 20);
    node.setParam(QStringLiteral("roiRectCol"), 20);
    node.setParam(QStringLiteral("roiRectWidth"), 20);
    node.setParam(QStringLiteral("roiRectHeight"), 20);
    node.setInputImage(OpencvUtil::matToImage(img));
    node.run(false);

    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(), "形态学用例执行失败");
    QCOMPARE(node.getParam(QStringLiteral("roiCenterX")).toDouble(), 30.0);
    QCOMPARE(node.getParam(QStringLiteral("roiCenterY")).toDouble(), 30.0);
    QCOMPARE(node.getParam(QStringLiteral("roiWidth")).toDouble(), 20.0);
    QCOMPARE(node.getParam(QStringLiteral("roiHeight")).toDouble(), 20.0);
    QCOMPARE(node.getParam(QStringLiteral("roiAngle")).toDouble(), 0.0);
}

// VM 滤波口径：高斯核/中值矩形核；ROI 外保留原图。
void NodeCoreTest::testFilterVmParamsAndRoi()
{
    auto runOn = [](HalconNode &node, const cv::Mat &gray) -> cv::Mat {
        node.setInputImage(OpencvUtil::matToImage(gray));
        node.run(false);
        Q_ASSERT(node.getParam(QStringLiteral("moduleStatus")).toBool());
        auto out = node.getOutputData(1);
        Q_ASSERT(out && out->getImage().IsInitialized());
        return OpencvUtil::imageToMat(out->getImage());
    };

    // ① 高斯滤波：默认核 3，单像素亮点被摊开
    {
        BlurNode blur;
        blur.init();
        QCOMPARE(blur.getParam(QStringLiteral("gaussKernelSize")).toInt(), 3);
        cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
        img.at<uchar>(50, 50) = 255;
        cv::Mat out = runOn(blur, img);
        QVERIFY2(out.at<uchar>(50, 50) < 255, "高斯滤波应把单像素亮点摊开");
        QVERIFY2(out.at<uchar>(50, 50) > 0, "高斯滤波后中心仍应有能量");
        QCOMPARE(int(out.at<uchar>(10, 10)), 0);
    }

    // ② 中值滤波：方形 3×3 去除椒盐点
    {
        MedianFilterNode median;
        median.init();
        QCOMPARE(median.getParam(QStringLiteral("kernelWidth")).toInt(), 3);
        QCOMPARE(median.getParam(QStringLiteral("kernelHeight")).toInt(), 3);
        cv::Mat img(100, 100, CV_8U, cv::Scalar(100));
        img.at<uchar>(50, 50) = 255;
        cv::Mat out = runOn(median, img);
        QCOMPARE(int(out.at<uchar>(50, 50)), 100);
    }

    // ③ 中值滤波：矩形 5×3 走自研直方图路径
    {
        MedianFilterNode median;
        median.init();
        median.setParam(QStringLiteral("kernelWidth"), 5);
        median.setParam(QStringLiteral("kernelHeight"), 3);
        cv::Mat img(100, 100, CV_8U, cv::Scalar(100));
        img.at<uchar>(50, 50) = 255;
        cv::Mat out = runOn(median, img);
        QCOMPARE(int(out.at<uchar>(50, 50)), 100);
    }

    // ④ ROI 外保留原图：高斯/中值都只处理 ROI 内
    {
        cv::Mat img(100, 100, CV_8U, cv::Scalar(100));
        img.at<uchar>(50, 50) = 255;
        RoiShape roi;
        roi.type = RoiType::Rect;
        roi.p1 = QPointF(5, 5);
        roi.p2 = QPointF(25, 25);

        BlurNode blur;
        blur.init();
        blur.applyGeometryRoi(roi);
        cv::Mat blurOut = runOn(blur, img);
        QCOMPARE(int(blurOut.at<uchar>(50, 50)), 255);   // ROI 外原图

        MedianFilterNode median;
        median.init();
        median.applyGeometryRoi(roi);
        cv::Mat medianOut = runOn(median, img);
        QCOMPARE(int(medianOut.at<uchar>(50, 50)), 255);
    }
}

// VM 图像增强/归一化口径：锐化强度 100=1.0、对比度 100=不变、直方图均衡；ROI 外保留原图。
void NodeCoreTest::testEnhanceVmParamsAndRoi()
{
    auto runOn = [](HalconNode &node, const cv::Mat &gray) -> cv::Mat {
        node.setInputImage(OpencvUtil::matToImage(gray));
        node.run(false);
        Q_ASSERT(node.getParam(QStringLiteral("moduleStatus")).toBool());
        return OpencvUtil::imageToMat(node.getOutputImage());
    };

    // ① 锐化：默认强度 0 = 原图；强度 200 在台阶边缘产生过冲
    {
        SharpenNode sharpen;
        sharpen.init();
        QCOMPARE(sharpen.getParam(QStringLiteral("sharpenStrength")).toInt(), 0);
        QCOMPARE(sharpen.getParam(QStringLiteral("sharpenKernelSize")).toInt(), 3);
        cv::Mat img(100, 100, CV_8U, cv::Scalar(100));
        cv::rectangle(img, cv::Rect(50, 0, 50, 100), cv::Scalar(150), cv::FILLED);
        cv::Mat out = runOn(sharpen, img);
        cv::Mat diff;
        cv::absdiff(img, out, diff);
        QCOMPARE(cv::countNonZero(diff), 0);   // 强度 0 不锐化

        sharpen.setParam(QStringLiteral("sharpenStrength"), 200);
        out = runOn(sharpen, img);
        QVERIFY2(out.at<uchar>(50, 49) < 100, "锐化应让边缘暗侧更暗");
        QVERIFY2(out.at<uchar>(50, 50) > 150, "锐化应让边缘亮侧更亮");
    }

    // ② 对比度：默认 100 = 原图；200 以 128 为中心拉开
    {
        ContrastStretchNode contrast;
        contrast.init();
        QCOMPARE(contrast.getParam(QStringLiteral("contrastFactor")).toInt(), 100);
        cv::Mat img(100, 100, CV_8U, cv::Scalar(100));
        img.at<uchar>(20, 20) = 200;
        cv::Mat out = runOn(contrast, img);
        QCOMPARE(int(out.at<uchar>(10, 10)), 100);

        contrast.setParam(QStringLiteral("contrastFactor"), 200);
        out = runOn(contrast, img);
        QCOMPARE(int(out.at<uchar>(10, 10)), 72);    // 100 → 72
        QCOMPARE(int(out.at<uchar>(20, 20)), 255);   // 200 → 超上限饱和
    }

    // ③ 直方图均衡：低对比度渐变被拉开到 0~255
    {
        HistogramEqualizeNode equalize;
        equalize.init();
        cv::Mat img(100, 100, CV_8U);
        for (int y = 0; y < 100; ++y)
            for (int x = 0; x < 100; ++x)
                img.at<uchar>(y, x) = uchar(100 + x / 10);   // 100~109
        cv::Mat out = runOn(equalize, img);
        double mn = 0.0, mx = 0.0;
        cv::minMaxLoc(out, &mn, &mx);
        QVERIFY2(mn < 50.0 && mx > 200.0, "直方图均衡应拉开灰度范围");
    }

    // ④ ROI 外保留原图（对比度只作用于 ROI 内）
    {
        ContrastStretchNode contrast;
        contrast.init();
        contrast.setParam(QStringLiteral("contrastFactor"), 200);
        cv::Mat img(100, 100, CV_8U, cv::Scalar(100));
        RoiShape roi;
        roi.type = RoiType::Rect;
        roi.p1 = QPointF(5, 5);
        roi.p2 = QPointF(25, 25);
        contrast.applyGeometryRoi(roi);
        cv::Mat out = runOn(contrast, img);
        QCOMPARE(int(out.at<uchar>(50, 50)), 100);   // ROI 外原图
    }
}

// VM 归一化「均值标准差归一化」+ 图像缩放口径。
void NodeCoreTest::testNormalizeAndResizeVmParams()
{
    auto runOn = [](HalconNode &node, const cv::Mat &gray) -> cv::Mat {
        node.setInputImage(OpencvUtil::matToImage(gray));
        node.run(false);
        Q_ASSERT(node.getParam(QStringLiteral("moduleStatus")).toBool());
        return OpencvUtil::imageToMat(node.getOutputImage());
    };

    // ① 均值标准差归一化：原图均值 120/标准差 20 → 目标均值 128/标准差 20
    {
        GrayStretchNode normalize;
        normalize.init();
        QCOMPARE(normalize.getParam(QStringLiteral("meanVal")).toDouble(), 128.0);
        QCOMPARE(normalize.getParam(QStringLiteral("stdVal")).toDouble(), 20.0);
        cv::Mat img(100, 100, CV_8U, cv::Scalar(100));
        cv::rectangle(img, cv::Rect(50, 0, 50, 100), cv::Scalar(140), cv::FILLED);
        cv::Mat out = runOn(normalize, img);
        QCOMPARE(int(out.at<uchar>(10, 10)), 108);   // 100 → 108
        QCOMPARE(int(out.at<uchar>(10, 80)), 148);   // 140 → 148
    }

    // ② 归一化 ROI 外保留原图
    {
        GrayStretchNode normalize;
        normalize.init();
        cv::Mat img(100, 100, CV_8U, cv::Scalar(100));
        RoiShape roi;
        roi.type = RoiType::Rect;
        roi.p1 = QPointF(5, 5);
        roi.p2 = QPointF(25, 25);
        normalize.applyGeometryRoi(roi);
        cv::Mat out = runOn(normalize, img);
        QCOMPARE(int(out.at<uchar>(50, 50)), 100);   // ROI 外原图
    }

    // ③ 图像缩放：VM 默认 800×800；显式 200×100 最近邻
    {
        ResizeNode resize;
        resize.init();
        QCOMPARE(resize.getParam(QStringLiteral("widthValue")).toInt(), 800);
        QCOMPARE(resize.getParam(QStringLiteral("heightValue")).toInt(), 800);
        QCOMPARE(resize.getParam(QStringLiteral("interType")).toInt(), 1);
        QCOMPARE(resize.getParam(QStringLiteral("antiAliasing")).toBool(), false);

        cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(50, 0, 50, 100), cv::Scalar(255), cv::FILLED);
        resize.setParam(QStringLiteral("widthValue"), 200);
        resize.setParam(QStringLiteral("heightValue"), 100);
        resize.setParam(QStringLiteral("interType"), 0);   // 最近邻
        cv::Mat out = runOn(resize, img);
        QCOMPARE(out.cols, 200);
        QCOMPARE(out.rows, 100);
        QCOMPARE(int(out.at<uchar>(50, 150)), 255);
        QCOMPARE(int(out.at<uchar>(50, 50)), 0);
    }
}

// OP-051：缩放最近邻缩小逐像素真值与抗混叠区域平均真值。
void NodeCoreTest::testResizeNearestAndAreaTruth()
{
    auto runOn = [](ResizeNode &node, const cv::Mat &gray) -> cv::Mat {
        node.setInputImage(OpencvUtil::matToImage(gray));
        node.run(false);
        return OpencvUtil::imageToMat(ImageFrame(node.getOutputImage()));
    };
    ResizeNode node;
    node.init();
    node.setParam(QStringLiteral("interType"), 0);   // 最近邻
    node.setParam(QStringLiteral("antiAliasing"), false);

    // 12×12 缩到 8×8（输出下限 8）：dst(x,y) = src(floor(x*12/8), floor(y*12/8))，
    // 索引 0/1/3/4/6/7/9/10
    cv::Mat src(12, 12, CV_8UC1);
    for (int r = 0; r < 12; ++r)
        for (int c = 0; c < 12; ++c)
            src.at<uchar>(r, c) = uchar(r * 12 + c + 1);
    node.setParam(QStringLiteral("widthValue"), 8);
    node.setParam(QStringLiteral("heightValue"), 8);
    cv::Mat out = runOn(node, src);
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "缩放用例的前置执行失败了");
    QCOMPARE(out.rows, 8);
    QCOMPARE(out.cols, 8);
    const int idx[8] = {0, 1, 3, 4, 6, 7, 9, 10};
    for (int r = 0; r < 8; ++r) {
        for (int c = 0; c < 8; ++c) {
            const int expected = int(src.at<uchar>(idx[r], idx[c]));
            QVERIFY2(int(out.at<uchar>(r, c)) == expected,
                     qPrintable(QStringLiteral("最近邻缩小 (%1,%2) 期望 %3 实际 %4")
                                    .arg(r).arg(c).arg(expected)
                                    .arg(int(out.at<uchar>(r, c)))));
        }
    }

    // 16×16 四象限常量缩到 8×8：缩小 + 抗混叠走区域平均，输出等于各 2×2 源块均值
    cv::Mat blocks(16, 16, CV_8UC1, cv::Scalar(0));
    blocks(cv::Rect(0, 0, 8, 8)).setTo(10);
    blocks(cv::Rect(8, 0, 8, 8)).setTo(20);
    blocks(cv::Rect(0, 8, 8, 8)).setTo(30);
    blocks(cv::Rect(8, 8, 8, 8)).setTo(40);
    node.setParam(QStringLiteral("widthValue"), 8);
    node.setParam(QStringLiteral("heightValue"), 8);
    node.setParam(QStringLiteral("antiAliasing"), true);
    out = runOn(node, blocks);
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "缩放用例的前置执行失败了");
    QCOMPARE(out.rows, 8);
    QCOMPARE(out.cols, 8);
    for (int r = 0; r < 8; ++r) {
        for (int c = 0; c < 8; ++c) {
            const int expected = (r < 4 ? 0 : 20) + (c < 4 ? 10 : 20);
            QVERIFY2(int(out.at<uchar>(r, c)) == expected,
                     qPrintable(QStringLiteral("抗混叠区域平均 (%1,%2) 期望 %3 实际 %4")
                                    .arg(r).arg(c).arg(expected)
                                    .arg(int(out.at<uchar>(r, c)))));
        }
    }
}

// VM 仿射口径：平移/镜像/旋转；锁定输出尺寸 vs 扩展画布；常量/邻近复制填充。
void NodeCoreTest::testAffineVmParams()
{
    auto runOn = [](HalconNode &node, const cv::Mat &gray) -> cv::Mat {
        node.setInputImage(OpencvUtil::matToImage(gray));
        node.run(false);
        Q_ASSERT(node.getParam(QStringLiteral("moduleStatus")).toBool());
        return OpencvUtil::imageToMat(node.getOutputImage());
    };

    // ① 平移：默认 0；未锁定 → 画布扩展；锁定 → 原尺寸 + 常量填充
    {
        TranslateImageNode translate;
        translate.init();
        QCOMPARE(translate.getParam(QStringLiteral("moveXValue")).toInt(), 0);
        QCOMPARE(translate.getParam(QStringLiteral("moveYValue")).toInt(), 0);
        QCOMPARE(translate.getParam(QStringLiteral("lockOutputImageSize")).toBool(), false);

        cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
        img.at<uchar>(0, 0) = 255;
        translate.setParam(QStringLiteral("moveXValue"), 10);
        translate.setParam(QStringLiteral("moveYValue"), 5);
        cv::Mat out = runOn(translate, img);
        QCOMPARE(out.cols, 110);
        QCOMPARE(out.rows, 105);
        QCOMPARE(int(out.at<uchar>(5, 10)), 255);

        translate.setParam(QStringLiteral("lockOutputImageSize"), true);
        translate.setParam(QStringLiteral("extensionValue"), 200);
        out = runOn(translate, img);
        QCOMPARE(out.cols, 100);
        QCOMPARE(out.rows, 100);
        QCOMPARE(int(out.at<uchar>(0, 0)), 200);   // 常量填充
        QCOMPARE(int(out.at<uchar>(5, 10)), 255);
    }

    // ② 镜像：水平 / 垂直 / 水平垂直
    {
        MirrorNode mirror;
        mirror.init();
        QCOMPARE(mirror.getParam(QStringLiteral("mirrorOrientation")).toInt(), 0);
        cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
        img.at<uchar>(0, 0) = 255;
        cv::Mat out = runOn(mirror, img);
        QCOMPARE(int(out.at<uchar>(0, 99)), 255);   // 水平翻转

        mirror.setParam(QStringLiteral("mirrorOrientation"), 1);
        out = runOn(mirror, img);
        QCOMPARE(int(out.at<uchar>(99, 0)), 255);   // 垂直翻转

        mirror.setParam(QStringLiteral("mirrorOrientation"), 2);
        out = runOn(mirror, img);
        QCOMPARE(int(out.at<uchar>(99, 99)), 255);  // 水平垂直
    }

    // ③ 旋转：0° 原图；90° 未锁定 → 画布扩展到旋转后包围盒
    {
        OpencvRotateNode rotate;
        rotate.init();
        QCOMPARE(rotate.getParam(QStringLiteral("rotateAngle")).toDouble(), 0.0);
        QCOMPARE(rotate.getParam(QStringLiteral("lockOutputImageSize")).toBool(), false);
        cv::Mat img(60, 100, CV_8U, cv::Scalar(0));   // 高 60、宽 100
        img.at<uchar>(0, 0) = 255;
        cv::Mat out = runOn(rotate, img);
        QCOMPARE(out.cols, 100);
        QCOMPARE(out.rows, 60);
        QCOMPARE(int(out.at<uchar>(0, 0)), 255);

        rotate.setParam(QStringLiteral("rotateAngle"), 90.0);
        out = runOn(rotate, img);
        QVERIFY(out.cols > 0 && out.rows > 0);
        QVERIFY2(out.rows > 60 || out.cols > 60, "90° 旋转后包围盒应扩展");
    }
}

// VM Blob 阈值口径：不二值化/单阈值/双阈值/自动/软阈值（固定/相对）+ 极性 + ROI。
// OP-051：旋转最近邻 + 锁尺寸的 90°/180°/270° 逐像素真值（奇数尺寸避开 0.5 取整歧义）。
void NodeCoreTest::testRotateNearestNeighborTruth()
{
    auto runOn = [](OpencvRotateNode &node, const cv::Mat &gray) -> cv::Mat {
        node.setInputImage(OpencvUtil::matToImage(gray));
        node.run(false);
        return OpencvUtil::imageToMat(ImageFrame(node.getOutputImage()));
    };
    auto expectMapped = [](const cv::Mat &out, const cv::Mat &src, int angle) {
        QCOMPARE(out.rows, src.rows);
        QCOMPARE(out.cols, src.cols);
        const int n = src.rows - 1;
        for (int r = 0; r < out.rows; ++r) {
            for (int c = 0; c < out.cols; ++c) {
                int sr = r;
                int sc = c;
                if (angle == 90) {          // dst(r,c) = src(c, n-r)
                    sr = c;
                    sc = n - r;
                } else if (angle == 180) {  // dst(r,c) = src(n-r, n-c)
                    sr = n - r;
                    sc = n - c;
                } else if (angle == 270) {  // dst(r,c) = src(n-c, r)
                    sr = n - c;
                    sc = r;
                }
                QVERIFY2(int(out.at<uchar>(r, c)) == int(src.at<uchar>(sr, sc)),
                         qPrintable(QStringLiteral("角度 %1 像素 (%2,%3) 期望 %4 实际 %5")
                                        .arg(angle).arg(r).arg(c)
                                        .arg(int(src.at<uchar>(sr, sc)))
                                        .arg(int(out.at<uchar>(r, c)))));
            }
        }
    };

    cv::Mat src(3, 3, CV_8UC1);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            src.at<uchar>(r, c) = uchar(r * 3 + c + 1);   // 1..9 互异

    OpencvRotateNode node;
    node.init();
    node.setParam(QStringLiteral("interpolation"), 0);       // 最近邻
    node.setParam(QStringLiteral("extensionType"), 0);       // 常量
    node.setParam(QStringLiteral("extensionValue"), 0);
    node.setParam(QStringLiteral("lockOutputImageSize"), true);

    // 3×3 锁尺寸：0° 恒等，90°/180°/270° 逐像素对位
    for (int angle : {0, 90, 180, 270}) {
        node.setParam(QStringLiteral("rotateAngle"), double(angle));
        cv::Mat out = runOn(node, src);
        QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
                 "图像旋转用例的前置执行失败了");
        QCOMPARE(out.rows, 3);
        QCOMPARE(out.cols, 3);
        expectMapped(out, src, angle);
    }

    // 5×5 方形不锁尺寸：90° 旋转后画布仍 5×5，逐像素同映射
    cv::Mat square(5, 5, CV_8UC1);
    for (int r = 0; r < 5; ++r)
        for (int c = 0; c < 5; ++c)
            square.at<uchar>(r, c) = uchar(r * 5 + c + 1);   // 1..25 互异
    node.setParam(QStringLiteral("lockOutputImageSize"), false);
    node.setParam(QStringLiteral("rotateAngle"), 90.0);
    cv::Mat out = runOn(node, square);
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "图像旋转用例的前置执行失败了");
    expectMapped(out, square, 90);

    // 5×3 非方形不锁尺寸 90°：画布取原画布∪旋转后画布=5×5，列 0/4 落在源图外填 0，
    // 中间三列逐像素 dst(r,c) = src(row=c-1, col=4-r)
    cv::Mat rect(3, 5, CV_8UC1);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 5; ++c)
            rect.at<uchar>(r, c) = uchar(r * 5 + c + 1);   // 1..15 互异
    node.setParam(QStringLiteral("extensionType"), 0);
    node.setParam(QStringLiteral("extensionValue"), 0);
    out = runOn(node, rect);
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "图像旋转用例的前置执行失败了");
    QCOMPARE(out.rows, 5);
    QCOMPARE(out.cols, 5);
    for (int r = 0; r < 5; ++r) {
        for (int c = 0; c < 5; ++c) {
            const int expected = (c == 0 || c == 4) ? 0 : int(rect.at<uchar>(c - 1, 4 - r));
            QVERIFY2(int(out.at<uchar>(r, c)) == expected,
                     qPrintable(QStringLiteral("非方形不锁尺寸 90° 像素 (%1,%2) 期望 %3 实际 %4")
                                    .arg(r).arg(c).arg(expected)
                                    .arg(int(out.at<uchar>(r, c)))));
        }
    }

    // 5×3 锁尺寸 90°：画布仍 5×3，列 0/4 落在源图外填常量 77
    node.setParam(QStringLiteral("lockOutputImageSize"), true);
    node.setParam(QStringLiteral("rotateAngle"), 90.0);
    node.setParam(QStringLiteral("extensionType"), 0);
    node.setParam(QStringLiteral("extensionValue"), 77);
    out = runOn(node, rect);
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "图像旋转用例的前置执行失败了");
    QCOMPARE(out.rows, 3);
    QCOMPARE(out.cols, 5);
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 5; ++c) {
            const int expected = (c == 0 || c == 4) ? 77 : int(rect.at<uchar>(c - 1, 3 - r));
            QVERIFY2(int(out.at<uchar>(r, c)) == expected,
                     qPrintable(QStringLiteral("锁尺寸 90° 像素 (%1,%2) 期望 %3 实际 %4")
                                    .arg(r).arg(c).arg(expected)
                                    .arg(int(out.at<uchar>(r, c)))));
        }
    }

    // 邻近复制：越界列复制源图边界行
    node.setParam(QStringLiteral("extensionType"), 1);
    out = runOn(node, rect);
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "图像旋转用例的前置执行失败了");
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 5; ++c) {
            const int sr = (c == 0) ? 0 : ((c == 4) ? 2 : c - 1);
            const int expected = int(rect.at<uchar>(sr, 3 - r));
            QVERIFY2(int(out.at<uchar>(r, c)) == expected,
                     qPrintable(QStringLiteral("邻近复制 90° 像素 (%1,%2) 期望 %3 实际 %4")
                                    .arg(r).arg(c).arg(expected)
                                    .arg(int(out.at<uchar>(r, c)))));
        }
    }

    // 360° 锁尺寸等同 0°：原样返回
    node.setParam(QStringLiteral("extensionType"), 0);
    node.setParam(QStringLiteral("extensionValue"), 0);
    node.setParam(QStringLiteral("rotateAngle"), 360.0);
    out = runOn(node, rect);
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "图像旋转用例的前置执行失败了");
    QCOMPARE(out.rows, 3);
    QCOMPARE(out.cols, 5);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 5; ++c)
            QCOMPARE(int(out.at<uchar>(r, c)), int(rect.at<uchar>(r, c)));
}

// OP-051：旋转双线性插值——整数角度逐像素对位，45° 常量图内部保持原值、外部常量填充。
void NodeCoreTest::testRotateBilinearTruth()
{
    auto runOn = [](OpencvRotateNode &node, const cv::Mat &gray) -> cv::Mat {
        node.setInputImage(OpencvUtil::matToImage(gray));
        node.run(false);
        return OpencvUtil::imageToMat(ImageFrame(node.getOutputImage()));
    };
    cv::Mat src(3, 3, CV_8UC1);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            src.at<uchar>(r, c) = uchar(r * 3 + c + 1);   // 1..9 互异

    OpencvRotateNode node;
    node.init();
    node.setParam(QStringLiteral("interpolation"), 1);       // 双线性
    node.setParam(QStringLiteral("extensionType"), 0);
    node.setParam(QStringLiteral("extensionValue"), 0);
    node.setParam(QStringLiteral("lockOutputImageSize"), true);

    // 3×3 锁尺寸：0°/90°/180°/270° 落在整数像素上，双线性与最近邻映射一致
    for (int angle : {0, 90, 180, 270}) {
        node.setParam(QStringLiteral("rotateAngle"), double(angle));
        cv::Mat out = runOn(node, src);
        QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
                 "图像旋转用例的前置执行失败了");
        QCOMPARE(out.rows, 3);
        QCOMPARE(out.cols, 3);
        const int n = 2;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                int sr = r;
                int sc = c;
                if (angle == 90) { sr = c; sc = n - r; }
                else if (angle == 180) { sr = n - r; sc = n - c; }
                else if (angle == 270) { sr = n - c; sc = r; }
                QVERIFY2(int(out.at<uchar>(r, c)) == int(src.at<uchar>(sr, sc)),
                         qPrintable(QStringLiteral("双线性角度 %1 像素 (%2,%3) 期望 %4 实际 %5")
                                        .arg(angle).arg(r).arg(c)
                                        .arg(int(src.at<uchar>(sr, sc)))
                                        .arg(int(out.at<uchar>(r, c)))));
            }
        }
    }

    // 45° 常量图 9×9 锁尺寸双线性：源方块内部点保持常量 100，源方块外常量填充 0。
    // 逆映射 x_src = 4 + a(u-v)、y_src = 4 + a(u+v)（u=c-4、v=r-4、a=√2/2）：
    // 中心与四边中点在源图内（如 (4,0) → (1.17,1.17)），四角在源图外（(0,0) → (4,-1.66)）。
    cv::Mat flat(9, 9, CV_8UC1, cv::Scalar(100));
    node.setParam(QStringLiteral("lockOutputImageSize"), true);
    node.setParam(QStringLiteral("rotateAngle"), 45.0);
    node.setParam(QStringLiteral("extensionValue"), 0);
    cv::Mat out = runOn(node, flat);
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "图像旋转用例的前置执行失败了");
    QCOMPARE(out.rows, 9);
    QCOMPARE(out.cols, 9);
    QCOMPARE(int(out.at<uchar>(4, 4)), 100);
    QCOMPARE(int(out.at<uchar>(4, 0)), 100);
    QCOMPARE(int(out.at<uchar>(0, 4)), 100);
    QCOMPARE(int(out.at<uchar>(4, 8)), 100);
    QCOMPARE(int(out.at<uchar>(8, 4)), 100);
    QCOMPARE(int(out.at<uchar>(0, 0)), 0);
    QCOMPARE(int(out.at<uchar>(0, 8)), 0);
    QCOMPARE(int(out.at<uchar>(8, 0)), 0);
    QCOMPARE(int(out.at<uchar>(8, 8)), 0);
}

void NodeCoreTest::testBlobThresholdVmModes()
{
    OpencvBlobNode blob;
    blob.init();
    QCOMPARE(blob.getParam(QStringLiteral("thresholdType")).toInt(), 1);   // 默认单阈值
    QCOMPARE(blob.getParam(QStringLiteral("lowThreshold")).toInt(), 100);
    QCOMPARE(blob.getParam(QStringLiteral("highThreshold")).toInt(), 150);
    QCOMPARE(blob.getParam(QStringLiteral("findNum")).toInt(), 100);

    auto runOn = [&blob](const cv::Mat &gray) {
        blob.setInputImage(OpencvUtil::matToImage(gray));
        blob.run(false);
        // Release 下 Q_ASSERT 会被编译掉，前置条件必须走 QVERIFY2 才真的守得住
        QVERIFY2(blob.getParam(QStringLiteral("moduleStatus")).toBool(),
                 "Blob 用例的前置执行失败了");
    };

    // ① 单阈值 + 亮于背景
    {
        cv::Mat img(60, 60, CV_8U, cv::Scalar(100));
        cv::rectangle(img, cv::Rect(10, 10, 20, 20), cv::Scalar(200), cv::FILLED);
        blob.setParam(QStringLiteral("thresholdType"), 1);
        blob.setParam(QStringLiteral("polarity"), 0);
        blob.setParam(QStringLiteral("lowThreshold"), 150);
        runOn(img);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 1);
        QCOMPARE(blob.getParam(QStringLiteral("maxBlobArea")).toDouble(), 400.0);
    }

    // ② 单阈值 + 暗于背景
    {
        cv::Mat img(60, 60, CV_8U, cv::Scalar(200));
        cv::rectangle(img, cv::Rect(10, 10, 20, 20), cv::Scalar(50), cv::FILLED);
        blob.setParam(QStringLiteral("polarity"), 1);
        blob.setParam(QStringLiteral("lowThreshold"), 150);
        runOn(img);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 1);
        QCOMPARE(blob.getParam(QStringLiteral("maxBlobArea")).toDouble(), 400.0);
    }

    // ③ 双阈值：低<高 → 区间内
    {
        cv::Mat img(60, 60, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(10, 10, 10, 10), cv::Scalar(120), cv::FILLED);
        blob.setParam(QStringLiteral("thresholdType"), 2);
        blob.setParam(QStringLiteral("lowThreshold"), 100);
        blob.setParam(QStringLiteral("highThreshold"), 150);
        runOn(img);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 1);
        QCOMPARE(blob.getParam(QStringLiteral("maxBlobArea")).toDouble(), 100.0);
    }

    // ④ 双阈值：低>高 → 区间外（120 在区间内被排除，0 成为前景）
    {
        cv::Mat img(60, 60, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(10, 10, 10, 10), cv::Scalar(120), cv::FILLED);
        blob.setParam(QStringLiteral("lowThreshold"), 150);
        blob.setParam(QStringLiteral("highThreshold"), 100);
        runOn(img);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 1);
        QCOMPARE(blob.getParam(QStringLiteral("maxBlobArea")).toDouble(), 60.0 * 60 - 100);
    }

    // ⑤ 软阈值（固定）：柔和度 0 时等价硬阈值（亮于背景）
    {
        cv::Mat img(60, 60, CV_8U, cv::Scalar(100));
        cv::rectangle(img, cv::Rect(10, 10, 20, 20), cv::Scalar(200), cv::FILLED);
        blob.setParam(QStringLiteral("thresholdType"), 4);
        blob.setParam(QStringLiteral("softLowThreshold"), 100);
        blob.setParam(QStringLiteral("softHighThreshold"), 150);
        blob.setParam(QStringLiteral("softness"), 0);
        blob.setParam(QStringLiteral("polarity"), 0);
        runOn(img);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 1);
        QCOMPARE(blob.getParam(QStringLiteral("maxBlobArea")).toDouble(), 400.0);
    }

    // ⑥ ROI：只统计 ROI 内那个 Blob
    {
        cv::Mat img(80, 80, CV_8U, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(5, 5, 10, 10), cv::Scalar(255), cv::FILLED);
        cv::rectangle(img, cv::Rect(50, 50, 10, 10), cv::Scalar(255), cv::FILLED);
        blob.setParam(QStringLiteral("thresholdType"), 1);
        blob.setParam(QStringLiteral("polarity"), 0);
        blob.setParam(QStringLiteral("lowThreshold"), 100);
        RoiShape roi;
        roi.type = RoiType::Rect;
        roi.p1 = QPointF(0, 0);
        roi.p2 = QPointF(30, 30);
        blob.applyGeometryRoi(roi);
        runOn(img);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 1);
        QCOMPARE(blob.getParam(QStringLiteral("maxBlobArea")).toDouble(), 100.0);
    }
}

// VM Blob 批 2：矩形度 / 轴比 / 周长等形状筛选（每项 enable + min/max）。
void NodeCoreTest::testBlobShapeFilters()
{
    OpencvBlobNode blob;
    blob.init();
    QCOMPARE(blob.getParam(QStringLiteral("selectByArea")).toBool(), true);
    QCOMPARE(blob.getParam(QStringLiteral("selectByRectWidth")).toBool(), false);
    QCOMPARE(blob.getParam(QStringLiteral("selectByRectangularity")).toBool(), false);

    auto runOn = [&blob](const cv::Mat &gray) {
        blob.setInputImage(OpencvUtil::matToImage(gray));
        blob.run(false);
        // 本用例有些配置会「全部被筛掉 → 判红」，那是预期结果，不能拿 moduleStatus
        // 当执行成功的前置（旧 Q_ASSERT 在 Release 被编译掉，一直没暴露）。
        // 这里只确认 run 真的写出过结果字段。
        QVERIFY2(blob.getParam(QStringLiteral("blobCount")).isValid(),
                 "Blob 形状筛选用例没有产出结果字段");
    };
    auto resetFilters = [&blob]() {
        blob.setParam(QStringLiteral("selectByRectangularity"), false);
        blob.setParam(QStringLiteral("axisRatioEnable"), false);
        blob.setParam(QStringLiteral("selectByPerimeter"), false);
    };

    // ① 矩形度：方块通过，三角形被筛掉
    {
        cv::Mat square(60, 60, CV_8U, cv::Scalar(0));
        cv::rectangle(square, cv::Rect(20, 20, 20, 20), cv::Scalar(255), cv::FILLED);
        blob.setParam(QStringLiteral("selectByRectangularity"), true);
        blob.setParam(QStringLiteral("minRectangularity"), 0.9);
        runOn(square);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 1);

        cv::Mat tri(60, 60, CV_8U, cv::Scalar(0));
        std::vector<cv::Point> pts{{10, 50}, {50, 50}, {30, 10}};
        cv::fillConvexPoly(tri, pts, cv::Scalar(255));
        runOn(tri);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 0);
    }

    // ② 轴比：方块通过，细长矩形被筛掉
    {
        resetFilters();
        blob.setParam(QStringLiteral("axisRatioEnable"), true);
        blob.setParam(QStringLiteral("minAxisRatio"), 0.8);
        cv::Mat square(60, 60, CV_8U, cv::Scalar(0));
        cv::rectangle(square, cv::Rect(20, 20, 20, 20), cv::Scalar(255), cv::FILLED);
        runOn(square);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 1);

        cv::Mat longRect(60, 60, CV_8U, cv::Scalar(0));
        cv::rectangle(longRect, cv::Rect(25, 5, 10, 50), cv::Scalar(255), cv::FILLED);
        runOn(longRect);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 0);
    }

    // ③ 周长：20×20 方块周长≈80
    {
        resetFilters();
        blob.setParam(QStringLiteral("selectByPerimeter"), true);
        blob.setParam(QStringLiteral("minPerimeter"), 70.0);
        blob.setParam(QStringLiteral("maxPerimeter"), 100.0);
        cv::Mat square(60, 60, CV_8U, cv::Scalar(0));
        cv::rectangle(square, cv::Rect(20, 20, 20, 20), cv::Scalar(255), cv::FILLED);
        runOn(square);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 1);

        blob.setParam(QStringLiteral("minPerimeter"), 100.0);
        runOn(square);
        QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 0);
    }
}

// VM Blob 批 3：13 种排序特征 / 升序降序不排序；数量/面积/总面积为 OK/NG 条件。
void NodeCoreTest::testBlobSortAndJudgment()
{
    OpencvBlobNode blob;
    blob.init();
    QCOMPARE(blob.getParam(QStringLiteral("sortFeature")).toInt(), 0);   // 面积
    QCOMPARE(blob.getParam(QStringLiteral("sortMode")).toInt(), 1);      // 降序
    QCOMPARE(blob.getParam(QStringLiteral("okWhenNumIsZero")).toBool(), false);

    cv::Mat img(100, 100, CV_8U, cv::Scalar(0));
    cv::rectangle(img, cv::Rect(10, 10, 10, 10), cv::Scalar(255), cv::FILLED);    // 100
    cv::rectangle(img, cv::Rect(40, 10, 20, 20), cv::Scalar(255), cv::FILLED);    // 400
    cv::rectangle(img, cv::Rect(70, 10, 30, 30), cv::Scalar(255), cv::FILLED);    // 900
    blob.setInputImage(OpencvUtil::matToImage(img));

    // ① 面积降序 + 只留 2 个 → 900、400
    blob.setParam(QStringLiteral("findNum"), 2);
    blob.setParam(QStringLiteral("sortFeature"), 0);
    blob.setParam(QStringLiteral("sortMode"), 1);
    blob.run(false);
    QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 2);
    const auto list = blob.getOutputData(4);
    QVERIFY(list);
    const QVector<MeasureResult> rects = list->measureResults();
    QCOMPARE(rects.size(), 2);
    QCOMPARE(rects[0].value, 900.0);
    QCOMPARE(rects[1].value, 400.0);

    // ② 质心 X 升序 → 100、400、900
    blob.setParam(QStringLiteral("findNum"), 100);
    blob.setParam(QStringLiteral("sortFeature"), 4);
    blob.setParam(QStringLiteral("sortMode"), 0);
    blob.run(false);
    const QVector<MeasureResult> byX = blob.getOutputData(4)->measureResults();
    QCOMPARE(byX.size(), 3);
    QCOMPARE(byX[0].value, 100.0);
    QCOMPARE(byX[1].value, 400.0);
    QCOMPARE(byX[2].value, 900.0);

    // ③ 不排序：数量不变
    blob.setParam(QStringLiteral("sortMode"), 2);
    blob.run(false);
    QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 3);

    // ④ 数量检查：3 个 Blob 在 [2,5] 内 OK；[4,5] 判 NG
    blob.setParam(QStringLiteral("sortMode"), 1);
    blob.setParam(QStringLiteral("blobNumLimitEnable"), true);
    blob.setParam(QStringLiteral("blobNumLimitLow"), 2);
    blob.setParam(QStringLiteral("blobNumLimitHigh"), 5);
    blob.run(false);
    QVERIFY(blob.getParam(QStringLiteral("moduleStatus")).toBool());

    blob.setParam(QStringLiteral("blobNumLimitLow"), 4);
    blob.run(false);
    QVERIFY(!blob.getParam(QStringLiteral("moduleStatus")).toBool());
    QVERIFY(blob.getParam(QStringLiteral("judgeReason")).toString().contains(QStringLiteral("数量")));

    // ⑤ 单个 Blob 面积检查：100 不在 [200,1000] → NG
    blob.setParam(QStringLiteral("blobNumLimitEnable"), false);
    blob.setParam(QStringLiteral("blobAreaLimitEnable"), true);
    blob.setParam(QStringLiteral("blobAreaLimitLow"), 200.0);
    blob.setParam(QStringLiteral("blobAreaLimitHigh"), 1000.0);
    blob.run(false);
    QVERIFY(!blob.getParam(QStringLiteral("moduleStatus")).toBool());
    QVERIFY(blob.getParam(QStringLiteral("judgeReason")).toString().contains(QStringLiteral("面积")));

    // ⑥ 总面积检查：1400 在 [1000,2000] OK；上限 1000 NG
    blob.setParam(QStringLiteral("blobAreaLimitEnable"), false);
    blob.setParam(QStringLiteral("blobTotalAreaLimitEnable"), true);
    blob.setParam(QStringLiteral("blobTotalAreaLimitLow"), 1000.0);
    blob.setParam(QStringLiteral("blobTotalAreaLimitHigh"), 2000.0);
    blob.run(false);
    QVERIFY(blob.getParam(QStringLiteral("moduleStatus")).toBool());

    blob.setParam(QStringLiteral("blobTotalAreaLimitHigh"), 1000.0);
    blob.run(false);
    QVERIFY(!blob.getParam(QStringLiteral("moduleStatus")).toBool());
    QVERIFY(blob.getParam(QStringLiteral("judgeReason")).toString().contains(QStringLiteral("总面积")));

    // ⑦ 无目标：默认 NG；OKWhenNumIsZero=true → OK
    blob.setParam(QStringLiteral("blobTotalAreaLimitEnable"), false);
    cv::Mat empty(60, 60, CV_8U, cv::Scalar(0));
    blob.setInputImage(OpencvUtil::matToImage(empty));
    blob.run(false);
    QVERIFY(!blob.getParam(QStringLiteral("moduleStatus")).toBool());
    blob.setParam(QStringLiteral("okWhenNumIsZero"), true);
    blob.run(false);
    QVERIFY(blob.getParam(QStringLiteral("moduleStatus")).toBool());
}

void NodeCoreTest::testCropBasic()
{
    OpencvCropNode node;
    node.init();

    // 验证参数默认值
    QCOMPARE(node.getParam(QStringLiteral("row")).toInt(), 0);
    QCOMPARE(node.getParam(QStringLiteral("column")).toInt(), 0);
    QCOMPARE(node.getParam(QStringLiteral("height")).toInt(), 100);
    QCOMPARE(node.getParam(QStringLiteral("width")).toInt(), 100);

    // 设置参数
    node.setParam(QStringLiteral("row"), 50);
    node.setParam(QStringLiteral("column"), 50);
    node.setParam(QStringLiteral("height"), 200);
    node.setParam(QStringLiteral("width"), 200);

    QCOMPARE(node.getParam(QStringLiteral("row")).toInt(), 50);
    QCOMPARE(node.getParam(QStringLiteral("column")).toInt(), 50);
}

void NodeCoreTest::testImageFailureReasonsAndClampedRoiEcho()
{
    // Y2-a：越界裁剪框的回显必须等于实际输出区域
    OpencvCropNode crop;
    crop.init();
    crop.setParam(QStringLiteral("row"), 0);
    crop.setParam(QStringLiteral("column"), 190);
    crop.setParam(QStringLiteral("width"), 100);
    crop.setParam(QStringLiteral("height"), 100);
    crop.setInputImage(OpencvUtil::matToImage(cv::Mat(10, 10, CV_8UC1, cv::Scalar(80))));
    crop.run(false);
    QVERIFY(crop.getParam(QStringLiteral("moduleStatus")).toBool());
    const RoiShape roi = crop.geometryRoi();
    QCOMPARE(roi.p1, QPointF(9, 0));
    QCOMPARE(roi.p2, QPointF(10, 10));
    const auto out = crop.getOutputData(1);
    QVERIFY(out);
    const cv::Mat cropped = OpencvUtil::imageToMat(out->getImage());
    QCOMPARE(cropped.cols, 1);
    QCOMPARE(cropped.rows, 10);

    // Y2-b：自适应阈值要求 8U，非 8 位须给出可操作原因而不是 OpenCV assert
    OpencvAdaptiveThresholdNode adaptive;
    adaptive.init();
    adaptive.setInputImage(OpencvUtil::matToImage(cv::Mat(8, 8, CV_16UC1, cv::Scalar(1000))));
    adaptive.run(false);
    QVERIFY2(!adaptive.getParam(QStringLiteral("moduleStatus")).toBool(),
             "16 位输入不得直接进 cv::adaptiveThreshold");
    QVERIFY2(adaptive.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("8 位")),
             qPrintable(adaptive.getParam(QStringLiteral("lastError")).toString()));

    // Y2-c：颜色转换缺输入也必须写明原因
    ColorConversionNode conv;
    conv.init();
    QVERIFY2(!conv.execute(), "颜色转换无输入不得判绿");
    QVERIFY2(conv.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("输入图像")),
             qPrintable(conv.getParam(QStringLiteral("lastError")).toString()));
}

// OP-051：裁剪精确像素真值、越界钳到 1×1 与缺输入清理。
void NodeCoreTest::testCropExactPixelsAndFailureCleanup()
{
    cv::Mat src(5, 5, CV_8UC1);
    for (int r = 0; r < 5; ++r)
        for (int c = 0; c < 5; ++c)
            src.at<uchar>(r, c) = uchar(r * 10 + c + 1);

    OpencvCropNode crop;
    crop.init();
    crop.setParam(QStringLiteral("row"), 1);
    crop.setParam(QStringLiteral("column"), 2);
    crop.setParam(QStringLiteral("height"), 3);
    crop.setParam(QStringLiteral("width"), 2);
    crop.setInputImage(OpencvUtil::matToImage(src));
    crop.run(false);
    QVERIFY2(crop.getParam(QStringLiteral("moduleStatus")).toBool(),
             "ROI 裁剪精确区域应成功");
    cv::Mat out = OpencvUtil::imageToMat(ImageFrame(crop.getOutputImage()));
    QCOMPARE(out.rows, 3);
    QCOMPARE(out.cols, 2);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 2; ++c)
            QCOMPARE(int(out.at<uchar>(r, c)), int(src.at<uchar>(r + 1, c + 2)));
    // 回显与实际输出同口径
    const RoiShape roi = crop.geometryRoi();
    QCOMPARE(roi.p1, QPointF(2, 1));
    QCOMPARE(roi.p2, QPointF(4, 4));
    QCOMPARE(crop.getParam(QStringLiteral("roiEffectiveCol")).toInt(), 2);
    QCOMPARE(crop.getParam(QStringLiteral("roiEffectiveRow")).toInt(), 1);
    QCOMPARE(crop.getParam(QStringLiteral("roiEffectiveWidth")).toInt(), 2);
    QCOMPARE(crop.getParam(QStringLiteral("roiEffectiveHeight")).toInt(), 3);

    // 起点落在最后一像素：宽高钳到 1×1，回显 1×1
    crop.setParam(QStringLiteral("row"), 4);
    crop.setParam(QStringLiteral("column"), 4);
    crop.setParam(QStringLiteral("height"), 10);
    crop.setParam(QStringLiteral("width"), 10);
    crop.run(false);
    QVERIFY2(crop.getParam(QStringLiteral("moduleStatus")).toBool(),
             "越界裁剪钳到 1×1 应成功");
    out = OpencvUtil::imageToMat(ImageFrame(crop.getOutputImage()));
    QCOMPARE(out.rows, 1);
    QCOMPARE(out.cols, 1);
    QCOMPARE(int(out.at<uchar>(0, 0)), int(src.at<uchar>(4, 4)));
    const RoiShape tail = crop.geometryRoi();
    QCOMPARE(tail.p1, QPointF(4, 4));
    QCOMPARE(tail.p2, QPointF(5, 5));

    // 缺输入：判红并清掉上一轮输出与有效区域回显，不残留旧裁剪图
    crop.setInputImage(ImageFrame());
    crop.run(false);
    QVERIFY2(!crop.getParam(QStringLiteral("moduleStatus")).toBool(), "缺输入必须判红");
    QVERIFY2(crop.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("输入图像")),
             qPrintable(crop.getParam(QStringLiteral("lastError")).toString()));
    QVERIFY(!crop.getOutputData(1));
    QVERIFY2(!crop.getParam(QStringLiteral("roiEffectiveCol")).isValid()
             && !crop.getParam(QStringLiteral("roiEffectiveRow")).isValid(),
             "失败轮不得残留上一轮有效区域回显");
}

void NodeCoreTest::testDnnFailureFieldsDoNotStale()
{
    // AA2-a：训练失败必须清掉上一轮的样本统计
    OpencvTrainClassifierNode train;
    train.init();
    train.setParam(QStringLiteral("sampleCount"), 99);
    train.setParam(QStringLiteral("classCount"), 7);
    train.setParam(QStringLiteral("featDim"), 128);
    train.setParam(QStringLiteral("trainDir"), QString());
    train.setParam(QStringLiteral("saveModelPath"), QString());
    train.run(false);
    QVERIFY2(!train.getParam(QStringLiteral("moduleStatus")).toBool(), "训练缺路径必须判红");
    QCOMPARE(train.getParam(QStringLiteral("sampleCount")).toInt(), 0);
    QCOMPARE(train.getParam(QStringLiteral("classCount")).toInt(), 0);
    QCOMPARE(train.getParam(QStringLiteral("featDim")).toInt(), 0);

    // AA2-b：推理失败必须清掉类别名与 TopK（编号/置信度已在入口复位）
    DnnInferNode infer;
    infer.init();
    infer.setParam(QStringLiteral("topClassName"), QStringLiteral("旧类别"));
    infer.setParam(QStringLiteral("topKClasses"), QStringLiteral("旧类别|另一个"));
    infer.run(false);
    QVERIFY(infer.getParam(QStringLiteral("topClassName")).toString().isEmpty());
    QVERIFY(infer.getParam(QStringLiteral("topKClasses")).toString().isEmpty());

    // AA2-c：计数失败帧清「本帧新增/在跟」，累计计数保留跨帧语义
    ObjectCountingNode counter;
    counter.init();
    counter.setParam(QStringLiteral("addedThisFrame"), 5);
    counter.setParam(QStringLiteral("activeTracks"), 3);
    counter.setParam(QStringLiteral("countNote"), QStringLiteral("上一帧正常"));
    counter.run(false);
    QVERIFY2(!counter.getParam(QStringLiteral("moduleStatus")).toBool(), "计数节点无输入必须判红");
    QCOMPARE(counter.getParam(QStringLiteral("addedThisFrame")).toInt(), 0);
    QCOMPARE(counter.getParam(QStringLiteral("activeTracks")).toInt(), 0);
    QVERIFY2(counter.getParam(QStringLiteral("countNote")).toString().contains(QStringLiteral("本帧未完成")),
             qPrintable(counter.getParam(QStringLiteral("countNote")).toString()));
}

void NodeCoreTest::testImageArithDivByZero()
{
    OpencvImageArithNode node;
    node.init();

    // 测试除零保护
    node.setParam(QStringLiteral("op"), 3);  // 除法
    node.setParam(QStringLiteral("operandType"), 0);  // 常数
    node.setParam(QStringLiteral("constant"), 0.0);  // 除数为零

    // 验证参数设置正确
    QCOMPARE(node.getParam(QStringLiteral("op")).toInt(), 3);
    QCOMPARE(node.getParam(QStringLiteral("constant")).toDouble(), 0.0);
}

void NodeCoreTest::testImageArithSecondImageSlot()
{
    OpencvImageArithNode node;
    node.init();
    QCOMPARE(node.logicalInputPortCount(), 2);   // 主图 + 逻辑槽「图像2」

    cv::Mat a(8, 8, CV_8UC1, cv::Scalar(100));
    cv::Mat b(8, 8, CV_8UC1, cv::Scalar(50));
    node.setParam(QStringLiteral("operandType"), 1);
    node.setParam(QStringLiteral("op"), 0);
    node.setInputImage(OpencvUtil::matToImage(a));
    auto second = QSharedPointer<DataObject>::create();
    second->setImage(OpencvUtil::matToImage(b));
    node.setInputData(1, second);

    node.run(false);
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    const auto out = node.getOutputData(1);
    QVERIFY(out);
    const cv::Mat result = OpencvUtil::imageToMat(out->getImage());
    QCOMPARE(result.at<uchar>(0, 0), uchar(150));
}

void NodeCoreTest::testImageArithFailureReasons()
{
    const cv::Mat a(8, 8, CV_8UC1, cv::Scalar(100));
    OpencvImageArithNode node;
    node.init();
    node.setParam(QStringLiteral("operandType"), 1);
    node.setParam(QStringLiteral("op"), 0);
    node.setInputImage(OpencvUtil::matToImage(a));

    node.run(false);
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "缺少第二图像输入不得判绿");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("第二图像")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

    // 除数图含 0：不再静默返回分子，也不得与常数除零口径分叉
    cv::Mat b(8, 8, CV_8UC1, cv::Scalar(50));
    b.at<uchar>(0, 0) = 0;
    auto second = QSharedPointer<DataObject>::create();
    second->setImage(OpencvUtil::matToImage(b));
    node.setInputData(1, second);
    node.setParam(QStringLiteral("op"), 3);
    node.run(false);
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "除数图含 0 不得判绿");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("含 0")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
}

void NodeCoreTest::testMedianFilterRejectsNon8Bit()
{
    MedianFilterNode node;
    node.init();
    node.setParam(QStringLiteral("kernelWidth"), 5);
    node.setParam(QStringLiteral("kernelHeight"), 3);   // 矩形核走手写 uchar 直方图
    node.setInputImage(OpencvUtil::matToImage(cv::Mat(8, 8, CV_16UC1, cv::Scalar(1000))));
    node.run(false);
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "16 位图上的矩形中值滤波不得静默产出低字节垃圾图");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("8 位")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
}

void NodeCoreTest::testFormulaEvaluation()
{
    FormulaNode node;
    node.init();

    // 测试公式求值（通过静态方法）
    QMap<QString, double> vars;
    vars["p0"] = 10.0;
    vars["p1"] = 20.0;

    double result = 0.0;
    bool ok = FormulaNode::evaluate("(p0 + p1) * 2", vars, result);
    QVERIFY(ok);
    QCOMPARE(result, 60.0);

    // 测试除零保护
    vars["p2"] = 0.0;
    ok = FormulaNode::evaluate("p0 / p2", vars, result);
    QVERIFY(!ok);  // 应该失败

    // 测试函数
    ok = FormulaNode::evaluate("max(p0, p1)", vars, result);
    QVERIFY(ok);
    QCOMPARE(result, 20.0);
}

void NodeCoreTest::testImageReadAddSingleLocalFile()
{
    // 回归（2026-11-04 现场闪退）：addLocalImageFiles 在"加入后恰好 1 张"分支里
    // 先 setParam(mode=SingleImage) 再取 m_imageFiles.first()；前者会触发 updateImageFiles()
    // 把列表清空 ⇒ 对空表 first()，release 下越界读直接崩溃。
    // P10 摘除 ImageReadNode：同一"加 1 张不越界"契约由 MVS 本地模式承担
    MvsImageSourceNode node;
    node.init();

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("one.png"));
    QImage img(16, 12, QImage::Format_Grayscale8);
    img.fill(128);
    QVERIFY2(img.save(path), "测试图应能写入临时目录");

    QStringList files;
    files << path;
    QVERIFY2(node.addLocalImageFiles(files), "单张本地图应添加成功");
    QCOMPARE(node.localImageFiles().size(), 1);
    QVERIFY2(node.isLocalFileSource(), "加图后应切到本地文件模式");
}

void NodeCoreTest::testMvsLocalReadBehavior()
{
    // P10 修复 MVS 族的行为腿（原 mvsLocalSourceGuards 全是字符串断言，判据置死仍全绿）：
    // ① 成功读图的结果字段/模块状态经 getParam 回退基类可读；② 本地图区"指定某张"不自动
    // 前进且下一轮恢复；③ 失败原因 lastError 经 getParam 可读（结果表判红的真实链路）。
    MvsImageSourceNode node;
    node.init();

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QImage img(16, 12, QImage::Format_Grayscale8);
    img.fill(128);
    const QString a = dir.filePath(QStringLiteral("a.png"));
    const QString b = dir.filePath(QStringLiteral("b.png"));
    QVERIFY2(img.save(a) && img.save(b), "测试图应能写入临时目录");

    node.setParam(QStringLiteral("filePath"), dir.path());
    node.setParam(QStringLiteral("autoSwitch"), true);

    QVERIFY2(node.execute(), "本地读图应成功");
    QCOMPARE(node.getParam(QStringLiteral("moduleStatus")).toBool(), true);
    QCOMPARE(node.getParam(QStringLiteral("outputImageWidth")).toInt(), 16);
    QCOMPARE(node.getParam(QStringLiteral("outputImageHeight")).toInt(), 12);
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "成功轮不应残留失败原因");

    // 一次性前进：显式禁止的本轮不前进（原实现标志只由无人调用的 run(false) 设置，恒 true）
    node.setLocalImageIndex(0);
    node.setAdvanceThisRound(false);
    QVERIFY2(node.execute(), "指定张应能读出");
    QCOMPARE(node.currentLocalImageIndex(), 0);
    QVERIFY2(node.execute(), "下一轮应能读出");
    QCOMPARE(node.currentLocalImageIndex(), 1);

    // 失败原因可见：路径不存在 → fail() 写 m_params["lastError"]，getParam 必须取到
    MvsImageSourceNode bad;
    bad.init();
    bad.setParam(QStringLiteral("filePath"), dir.filePath(QStringLiteral("not_there")));
    QVERIFY2(!bad.execute(), "不存在的本地路径应判失败");
    const QString why = bad.getParam(QStringLiteral("lastError")).toString();
    QVERIFY2(!why.trimmed().isEmpty(), "失败原因必须经 getParam 可读（结果表判红）");
    QCOMPARE(bad.getParam(QStringLiteral("moduleStatus")).toBool(), false);
}

void NodeCoreTest::testMvsImageSourceStateCleanupContract()
{
    // MVS 图像源自定义 process()/run() 不经过基类清场：失败轮必须显式判红、写原因、
    // 清掉上一轮输出端口与派生结果字段；失败后成功必须恢复绿灯并清原因。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QImage img(16, 12, QImage::Format_Grayscale8);
    img.fill(128);
    const QString good = dir.filePath(QStringLiteral("good.png"));
    QVERIFY2(img.save(good), "测试图应能写入临时目录");

    MvsImageSourceNode node;
    node.init();
    node.setParam(QStringLiteral("filePath"), good);
    QVERIFY2(node.execute(), "本地读图应成功");
    QVERIFY2(node.getOutputData(0), "成功轮必须有图像输出");
    QCOMPARE(node.getParam(QStringLiteral("outputImageWidth")).toInt(), 16);
    QCOMPARE(node.getParam(QStringLiteral("outputImageHeight")).toInt(), 12);
    QCOMPARE(node.getParam(QStringLiteral("imageName")).toString(), QStringLiteral("good.png"));

    // ① 本地文件失败（execute 路径）：旧输出与派生字段必须清空，并判红写原因
    const QString missing = dir.filePath(QStringLiteral("missing.png"));
    node.setParam(QStringLiteral("filePath"), missing);
    QVERIFY2(!node.execute(), "不存在的本地路径应失败");
    QVERIFY2(!node.getOutputData(0), "失败轮不得残留上一轮输出图像");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "失败轮必须判红");
    QVERIFY2(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
             "失败轮必须写 lastError");
    QCOMPARE(node.getParam(QStringLiteral("outputImageWidth")).toInt(), 0);
    QCOMPARE(node.getParam(QStringLiteral("outputImageHeight")).toInt(), 0);
    QVERIFY2(node.getParam(QStringLiteral("imageName")).toString().isEmpty(),
             "失败轮不得残留上一轮文件名");

    // ② 失败后成功：状态/原因恢复，输出重新发布
    node.setParam(QStringLiteral("filePath"), good);
    QVERIFY2(node.execute(), "恢复有效路径后应成功");
    QVERIFY2(node.getOutputData(0), "恢复成功轮必须有输出");
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(), "成功轮必须恢复绿灯");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "成功轮不得残留上一轮失败原因");

    // ③ 直接 run(false) 失败轮：空目录没有可读图像，必须清场/判红/写原因
    const QString emptyDir = dir.filePath(QStringLiteral("empty"));
    QVERIFY(QDir().mkpath(emptyDir));
    node.run(false);
    QVERIFY2(node.getOutputData(0), "直接 run 成功轮应有输出");
    node.setParam(QStringLiteral("filePath"), emptyDir);
    node.run(false);
    QVERIFY2(!node.getOutputData(0), "直接 run 失败轮不得残留上一轮输出");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "直接 run 失败轮必须判红");
    QVERIFY2(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
             "直接 run 失败轮必须写原因");
    QVERIFY2(node.getParam(QStringLiteral("imageName")).toString().isEmpty(),
             "直接 run 失败轮不得残留上一轮文件名");

    // ④ 相机源未选相机：先本地成功再切相机，旧图与结果字段必须清空
    node.setParam(QStringLiteral("filePath"), good);
    QVERIFY2(node.execute(), "切回本地单文件应成功");
    node.setParam(QStringLiteral("sourceType"), MvsImageSourceNode::CAMERA);
    node.setParam(QStringLiteral("cameraName"), QString());
    node.setParam(QStringLiteral("globalCameraName"), QString());
    QVERIFY2(!node.execute(), "未选择相机时相机源必须显式失败");
    QVERIFY2(!node.getOutputData(0), "相机源失败轮不得残留上一轮本地图输出");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "未选相机必须红灯");
    QVERIFY2(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
             "未选相机必须写原因");
    QVERIFY2(node.getParam(QStringLiteral("imageName")).toString().isEmpty(),
             "切相机失败后不得残留上一轮本地文件名");

    // 直接 run(false) 走未选相机分支时同样必须清场/判红/写原因
    node.run(false);
    QVERIFY2(!node.getOutputData(0), "直接 run 未选相机不得输出旧图");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "直接 run 未选相机必须红灯");
    QVERIFY2(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
             "直接 run 未选相机必须写原因");
}

void NodeCoreTest::testMvsLocalImageJsonRelPath()
{
    // P10 修复：方案目录内的本地图清单写相对形态，搬家后按新方案锚解析回新位置。
    QTemporaryDir oldDir, newDir;
    QVERIFY(oldDir.isValid() && newDir.isValid());
    QImage img(8, 6, QImage::Format_Grayscale8);
    img.fill(100);
    const QString oldImg = oldDir.filePath(QStringLiteral("a.png"));
    const QString newImg = newDir.filePath(QStringLiteral("a.png"));
    QVERIFY2(img.save(oldImg) && QFile::copy(oldImg, newImg), "两处测试图应就位");

    const QString oldScheme = oldDir.filePath(QStringLiteral("scheme.vfp"));
    const QString newScheme = newDir.filePath(QStringLiteral("scheme.vfp"));
    ProjectPaths::setCurrentSchemeFilePath(oldScheme);
    MvsImageSourceNode src;
    src.init();
    src.setParam(QStringLiteral("filePath"), oldImg);
    const QJsonObject json = src.toJson();
    const QJsonArray files = json.value(QStringLiteral("localImageFiles")).toArray();
    QCOMPARE(files.size(), 1);
    const QString stored = files.at(0).toString();
    QVERIFY2(!QFileInfo(stored).isAbsolute(), "方案内图必须写相对形态（原实现恒写绝对路径）");

    ProjectPaths::setCurrentSchemeFilePath(newScheme);
    MvsImageSourceNode dst;
    dst.init();
    dst.fromJson(json);
    QCOMPARE(dst.localImageFiles().size(), 1);
    QCOMPARE(dst.localImageFiles().at(0), newImg);
    ProjectPaths::setCurrentSchemeFilePath(QString());   // 腿尾净态
}

void NodeCoreTest::testHardwareWaitHoldsUntilFrameOrStop()
{
    // WS-18：硬触发同步取图的等待语义，用模拟的 SDK 取帧代替真相机（真机取证见执行清单）。
    // 码值与 MvErrorDefine.h 一致：MV_OK=0；MV_E_NODATA=超时、尚未触发；MV_E_HANDLE=句柄/断线类错误。
    using Outcome = MvsImageSourceNode::HardwareWaitOutcome;
    const int kOk = 0;
    const int kNoData = 0x80000007;
    const int kHandleErr = 0x80000000;
    const auto never = []() { return false; };
    const auto runWait = [&](const std::function<std::optional<int>()> &grab,
                             const std::function<bool()> &stop, int *lastRet) {
        return MvsImageSourceNode::waitHardwareFrame(grab, stop, kOk, kNoData, lastRet);
    };

    // 1) 没有触发：超时码反复返回，第 5 次才有帧 → 一直等，最终取到
    {
        int calls = 0;
        int last = -1;
        const Outcome r = runWait([&]() -> std::optional<int> { return ++calls < 5 ? kNoData : kOk; },
                                  never, &last);
        QCOMPARE(static_cast<int>(r), static_cast<int>(Outcome::Frame));
        QCOMPARE(calls, 5);
        QCOMPARE(last, kOk);
    }
    // 2) 第一次就有帧：必须真正调用取帧（旧写法 nRet 初值为 MV_OK，等待循环根本不执行）
    {
        int calls = 0;
        const Outcome r = runWait([&]() -> std::optional<int> { ++calls; return kOk; }, never, nullptr);
        QCOMPARE(static_cast<int>(r), static_cast<int>(Outcome::Frame));
        QCOMPARE(calls, 1);
    }
    // 3) 无触发时流程被停止：退出等待，结果是 Cancelled（调用方据此不走重连）
    {
        int calls = 0;
        bool stopped = false;
        const Outcome r = runWait([&]() -> std::optional<int> {
                                      if (++calls == 3)
                                          stopped = true;
                                      return kNoData;
                                  },
                                  [&]() { return stopped; }, nullptr);
        QCOMPARE(static_cast<int>(r), static_cast<int>(Outcome::Cancelled));
        QCOMPARE(calls, 3);
    }
    // 4) 启动时已停止：一次都不取
    {
        int calls = 0;
        const Outcome r = runWait([&]() -> std::optional<int> { ++calls; return kOk; },
                                  []() { return true; }, nullptr);
        QCOMPARE(static_cast<int>(r), static_cast<int>(Outcome::Cancelled));
        QCOMPARE(calls, 0);
    }
    // 5) 断线（非超时错误）：立即返回 Failed 并带出错误码，由调用方走重连
    {
        int calls = 0;
        int last = -1;
        const Outcome r = runWait([&]() -> std::optional<int> { ++calls; return kHandleErr; },
                                  never, &last);
        QCOMPARE(static_cast<int>(r), static_cast<int>(Outcome::Failed));
        QCOMPARE(calls, 1);
        QCOMPARE(last, kHandleErr);
    }
    // 6) 句柄已拆除：不再取帧
    {
        const Outcome r = runWait([]() -> std::optional<int> { return std::nullopt; }, never, nullptr);
        QCOMPARE(static_cast<int>(r), static_cast<int>(Outcome::HandleLost));
    }
}

void NodeCoreTest::testMvsPixelFormatMapping()
{
    // 像素格式映射：已知格式按真实深度/通道构造，未知格式（如 Bayer）显式失败并给格式码，
    // 不再按 Mono8 后备解释（Bayer/打包格式按 Mono8 读会静默错图）。
    const unsigned char mono8[4] = {10, 20, 30, 40};
    cv::Mat m8;
    QString why;
    QVERIFY2(MvsImageSourceNode::buildFrameMatFromPixelType(PixelType_Gvsp_Mono8, 2, 2, mono8,
                                                            &m8, &why),
             qPrintable(why));
    QCOMPARE(m8.type(), CV_8UC1);
    QCOMPARE(int(m8.at<uchar>(0, 0)), 10);
    QCOMPARE(int(m8.at<uchar>(1, 1)), 40);

    const unsigned char mono16[8] = {0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00};
    cv::Mat m16;
    QVERIFY2(MvsImageSourceNode::buildFrameMatFromPixelType(PixelType_Gvsp_Mono16, 2, 2, mono16,
                                                            &m16, &why),
             qPrintable(why));
    QCOMPARE(m16.type(), CV_16UC1);
    QCOMPARE(int(m16.at<ushort>(0, 0)), 1);
    QCOMPARE(int(m16.at<ushort>(1, 1)), 4);

    // RGB8_Packed：像素字节序 R,G,B → 输出 BGR
    const unsigned char rgb[3] = {200, 100, 50};
    cv::Mat mRgb;
    QVERIFY2(MvsImageSourceNode::buildFrameMatFromPixelType(PixelType_Gvsp_RGB8_Packed, 1, 1, rgb,
                                                            &mRgb, &why),
             qPrintable(why));
    QCOMPARE(mRgb.type(), CV_8UC3);
    const cv::Vec3b bgr = mRgb.at<cv::Vec3b>(0, 0);
    QCOMPARE(int(bgr[0]), 50);
    QCOMPARE(int(bgr[1]), 100);
    QCOMPARE(int(bgr[2]), 200);

    // 未知格式：BayerRG8 必须显式失败并带格式码
    cv::Mat bad;
    QString badWhy;
    QVERIFY2(!MvsImageSourceNode::buildFrameMatFromPixelType(PixelType_Gvsp_BayerRG8, 2, 2, mono8,
                                                             &bad, &badWhy),
             "未知像素格式不得按 Mono8 后备成功");
    QVERIFY(bad.empty());
    QVERIFY2(badWhy.contains(QStringLiteral("0x")), qPrintable(badWhy));
    QVERIFY2(badWhy.contains(QStringLiteral("不受支持")), qPrintable(badWhy));
}

void NodeCoreTest::testMvsProductionFrameMapping()
{
    // 生产 FIFO 帧映射：sequence=SDK 帧号、像素格式/尺寸/时间戳原样带入、字节为自有副本；
    // 未知格式/帧长度不足/尺寸无效显式失败并给可读原因。
    const unsigned char mono8[4] = {10, 20, 30, 40};
    ProductionFrame frame;
    QString why;
    QVERIFY2(MvsImageSourceNode::buildProductionFrame(PixelType_Gvsp_Mono8, 2, 2, mono8,
                                                      123456, 987654321, 4, &frame, &why),
             qPrintable(why));
    QCOMPARE(frame.sequence, quint64(123456));
    QCOMPARE(frame.width, 2);
    QCOMPARE(frame.height, 2);
    QCOMPARE(frame.pixelType, static_cast<int>(PixelType_Gvsp_Mono8));
    QCOMPARE(frame.timestampMs, qint64(987654321));
    QCOMPARE(frame.bytes.size(), 4);
    QCOMPARE(static_cast<unsigned char>(frame.bytes.at(3)), static_cast<unsigned char>(40));
    QCOMPARE(frame.triggerId, quint64(0));   // 触发令牌由采集端口盖章，映射层不伪造
    QVERIFY(frame.runId.isEmpty());
    QCOMPARE(frame.roundId, quint64(0));

    // Mono16：2 字节/像素
    const unsigned char mono16[8] = {0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00};
    ProductionFrame frame16;
    QVERIFY2(MvsImageSourceNode::buildProductionFrame(PixelType_Gvsp_Mono16, 2, 2, mono16,
                                                      7, 0, 8, &frame16, &why),
             qPrintable(why));
    QCOMPARE(frame16.bytes.size(), 8);
    QCOMPARE(frame16.pixelType, static_cast<int>(PixelType_Gvsp_Mono16));

    // RGB8_Packed：3 字节/像素；frameLen=0 时按像素格式推算长度
    const unsigned char rgb[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    ProductionFrame frameRgb;
    QVERIFY2(MvsImageSourceNode::buildProductionFrame(PixelType_Gvsp_RGB8_Packed, 2, 2, rgb,
                                                      9, 0, 0, &frameRgb, &why),
             qPrintable(why));
    QCOMPARE(frameRgb.bytes.size(), 12);

    // 未知像素格式：显式失败并带格式码
    ProductionFrame bad;
    QString badWhy;
    QVERIFY2(!MvsImageSourceNode::buildProductionFrame(PixelType_Gvsp_BayerRG8, 2, 2, mono8,
                                                       1, 0, 4, &bad, &badWhy),
             "未知像素格式不得进入生产帧队列");
    QVERIFY2(badWhy.contains(QStringLiteral("0x")), qPrintable(badWhy));
    QVERIFY2(badWhy.contains(QStringLiteral("不受支持")), qPrintable(badWhy));
    QVERIFY(bad.bytes.isEmpty());

    // 帧长度小于像素格式所需：显式失败
    ProductionFrame shortFrame;
    QString shortWhy;
    QVERIFY2(!MvsImageSourceNode::buildProductionFrame(PixelType_Gvsp_Mono8, 2, 2, mono8,
                                                       1, 0, 3, &shortFrame, &shortWhy),
             "帧长度不足不得截断入队");
    QVERIFY2(shortWhy.contains(QStringLiteral("帧长度")), qPrintable(shortWhy));

    // 尺寸无效：显式失败
    ProductionFrame noSize;
    QString sizeWhy;
    QVERIFY(!MvsImageSourceNode::buildProductionFrame(PixelType_Gvsp_Mono8, 0, 2, mono8,
                                                      1, 0, 4, &noSize, &sizeWhy));
    QVERIFY(!sizeWhy.isEmpty());
}

void NodeCoreTest::testMvsProductionFrameZeroCopyWrap()
{
    // WS-20：生产帧零拷贝包装成 Mat（不复制像素），池化缓冲随 Mat 生命周期存活并归还复用。
    MvsImageSourceNode node;
    node.init();
    const unsigned char mono8[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    ProductionFrame frame;
    QString why;
    QVERIFY2(node.buildProductionFramePooled(PixelType_Gvsp_Mono8, 4, 3, mono8, 5, 0, 12,
                                             &frame, &why), qPrintable(why));
    QVERIFY(frame.bufferOwner != nullptr);
    cv::Mat mat;
    QVERIFY2(MvsImageSourceNode::wrapProductionFrame(frame, &mat, &why), qPrintable(why));
    QCOMPARE(mat.type(), CV_8UC1);
    QCOMPARE(mat.cols, 4);
    QCOMPARE(mat.rows, 3);
    QCOMPARE(mat.data, reinterpret_cast<const uchar *>(frame.bytes.constData()));   // 零拷贝
    QCOMPARE(int(mat.at<uchar>(2, 3)), 12);
    const char *bufferAddress = frame.bytes.constData();
    // 帧对象销毁后 Mat 仍持有缓冲（池化所有者随 Mat 存活）。
    frame = ProductionFrame();
    QCOMPARE(int(mat.at<uchar>(1, 1)), 6);
    // Mat 释放后缓冲归还池：下一帧复用同一块内存。
    mat.release();
    ProductionFrame reused;
    QVERIFY2(node.buildProductionFramePooled(PixelType_Gvsp_Mono8, 4, 3, mono8, 6, 0, 12,
                                             &reused, &why), qPrintable(why));
    QCOMPARE(reused.bytes.constData(), bufferAddress);

    // 连续 200 帧：每帧包装后释放，缓冲始终复用同一块（池不随帧数增长）。
    const char *firstAddress = nullptr;
    for (int i = 0; i < 200; ++i) {
        ProductionFrame loopFrame;
        QVERIFY2(node.buildProductionFramePooled(PixelType_Gvsp_Mono8, 4, 3, mono8, 100 + i, 0, 12,
                                                 &loopFrame, &why), qPrintable(why));
        cv::Mat loopMat;
        QVERIFY2(MvsImageSourceNode::wrapProductionFrame(loopFrame, &loopMat, &why), qPrintable(why));
        if (i == 0)
            firstAddress = loopFrame.bytes.constData();
        else
            QCOMPARE(loopFrame.bytes.constData(), firstAddress);
        loopMat.release();
        loopFrame = ProductionFrame();
    }

    // RGB8_Packed：入队时一次拷贝完成 RGB→BGR，包装后像素为 BGR 且零拷贝。
    const unsigned char rgb[3] = {200, 100, 50};
    ProductionFrame rgbFrame;
    QVERIFY2(node.buildProductionFramePooled(PixelType_Gvsp_RGB8_Packed, 1, 1, rgb, 7, 0, 3,
                                             &rgbFrame, &why), qPrintable(why));
    cv::Mat bgr;
    QVERIFY2(MvsImageSourceNode::wrapProductionFrame(rgbFrame, &bgr, &why), qPrintable(why));
    QCOMPARE(bgr.type(), CV_8UC3);
    const cv::Vec3b px = bgr.at<cv::Vec3b>(0, 0);
    QCOMPARE(int(px[0]), 50);
    QCOMPARE(int(px[1]), 100);
    QCOMPARE(int(px[2]), 200);
    QCOMPARE(bgr.data, reinterpret_cast<const uchar *>(rgbFrame.bytes.constData()));

    // 离线帧（无池化所有者）：包装仍零拷贝，帧销毁后 Mat 靠 QByteArray 隐式共享保活。
    const unsigned char mono16[8] = {0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00};
    ProductionFrame offline;
    QVERIFY2(MvsImageSourceNode::buildProductionFrame(PixelType_Gvsp_Mono16, 2, 2, mono16,
                                                      8, 0, 8, &offline, &why), qPrintable(why));
    QVERIFY(offline.bufferOwner == nullptr);
    cv::Mat wide;
    QVERIFY2(MvsImageSourceNode::wrapProductionFrame(offline, &wide, &why), qPrintable(why));
    QCOMPARE(wide.type(), CV_16UC1);
    QCOMPARE(wide.data, reinterpret_cast<const uchar *>(offline.bytes.constData()));
    offline = ProductionFrame();
    QCOMPARE(int(wide.at<ushort>(1, 1)), 4);

    // 未知格式/长度不足：显式失败并给原因。
    ProductionFrame bad;
    bad.bytes = QByteArray(4, '\0');
    bad.width = 2;
    bad.height = 2;
    bad.pixelType = PixelType_Gvsp_BayerRG8;
    cv::Mat badMat;
    QString badWhy;
    QVERIFY(!MvsImageSourceNode::wrapProductionFrame(bad, &badMat, &badWhy));
    QVERIFY2(badWhy.contains(QStringLiteral("0x")), qPrintable(badWhy));
    ProductionFrame shortFrame;
    shortFrame.bytes = QByteArray(2, '\0');
    shortFrame.width = 2;
    shortFrame.height = 2;
    shortFrame.pixelType = PixelType_Gvsp_Mono8;
    QVERIFY(!MvsImageSourceNode::wrapProductionFrame(shortFrame, &badMat, &badWhy));
    QVERIFY2(badWhy.contains(QStringLiteral("帧长度")), qPrintable(badWhy));
}

void NodeCoreTest::testMvsFlowModeTriggerSync()
{
    // FlowMode → 相机触发模式映射：连续=自由运行、软触发=软触发、硬触发=硬触发；越界按自由运行。
    QCOMPARE(MvsImageSourceNode::triggerModeForFlowMode(0), MvsImageSourceNode::FREE_RUN);
    QCOMPARE(MvsImageSourceNode::triggerModeForFlowMode(1), MvsImageSourceNode::SOFTWARE_TRIGGER);
    QCOMPARE(MvsImageSourceNode::triggerModeForFlowMode(2), MvsImageSourceNode::HARDWARE_TRIGGER);
    QCOMPARE(MvsImageSourceNode::triggerModeForFlowMode(7), MvsImageSourceNode::FREE_RUN);

    // 工具栏切换 FlowMode 时节点触发模式跟着切（相机未开时只改参数，不碰 SDK）
    MvsImageSourceNode node;
    node.init();
    QCOMPARE(node.getParam(QStringLiteral("triggerMode")).toInt(),
             static_cast<int>(MvsImageSourceNode::FREE_RUN));
    node.syncTriggerModeFromFlowMode(2);
    QCOMPARE(node.getParam(QStringLiteral("triggerMode")).toInt(),
             static_cast<int>(MvsImageSourceNode::HARDWARE_TRIGGER));
    node.syncTriggerModeFromFlowMode(1);
    QCOMPARE(node.getParam(QStringLiteral("triggerMode")).toInt(),
             static_cast<int>(MvsImageSourceNode::SOFTWARE_TRIGGER));
    node.syncTriggerModeFromFlowMode(0);
    QCOMPARE(node.getParam(QStringLiteral("triggerMode")).toInt(),
             static_cast<int>(MvsImageSourceNode::FREE_RUN));
}

void NodeCoreTest::testMvsFollowFlowModeCompatibility()
{
    // OP-040：FlowMode 兼容开关——新方案默认跟随流程运行模式；旧方案缺键时保持节点自身触发模式。
    QCOMPARE(MvsImageSourceNode::resolveEffectiveTrigger(2, MvsImageSourceNode::FREE_RUN, true),
             MvsImageSourceNode::HARDWARE_TRIGGER);
    QCOMPARE(MvsImageSourceNode::resolveEffectiveTrigger(1, MvsImageSourceNode::FREE_RUN, true),
             MvsImageSourceNode::SOFTWARE_TRIGGER);
    QCOMPARE(MvsImageSourceNode::resolveEffectiveTrigger(0, MvsImageSourceNode::HARDWARE_TRIGGER, true),
             MvsImageSourceNode::FREE_RUN);
    QCOMPARE(MvsImageSourceNode::resolveEffectiveTrigger(7, MvsImageSourceNode::SOFTWARE_TRIGGER, true),
             MvsImageSourceNode::FREE_RUN);
    // 兼容开关关闭：无论 FlowMode 是什么，都用节点自身 triggerMode。
    QCOMPARE(MvsImageSourceNode::resolveEffectiveTrigger(2, MvsImageSourceNode::FREE_RUN, false),
             MvsImageSourceNode::FREE_RUN);
    QCOMPARE(MvsImageSourceNode::resolveEffectiveTrigger(0, MvsImageSourceNode::SOFTWARE_TRIGGER, false),
             MvsImageSourceNode::SOFTWARE_TRIGGER);
    QCOMPARE(MvsImageSourceNode::resolveEffectiveTrigger(1, MvsImageSourceNode::HARDWARE_TRIGGER, false),
             MvsImageSourceNode::HARDWARE_TRIGGER);

    // 新节点默认跟随 FlowMode（既有行为不变）。
    MvsImageSourceNode node;
    node.init();
    QVERIFY(node.getParam(QStringLiteral("followFlowMode")).toBool());
    node.syncTriggerModeFromFlowMode(2);
    QCOMPARE(node.getParam(QStringLiteral("triggerMode")).toInt(),
             static_cast<int>(MvsImageSourceNode::HARDWARE_TRIGGER));

    // 关闭兼容开关后，工具栏 FlowMode 不再改写节点自身触发模式。
    node.setParam(QStringLiteral("followFlowMode"), false);
    QVERIFY(!node.getParam(QStringLiteral("followFlowMode")).toBool());
    node.setParam(QStringLiteral("triggerMode"),
                  static_cast<int>(MvsImageSourceNode::SOFTWARE_TRIGGER));
    node.syncTriggerModeFromFlowMode(0);
    QCOMPARE(node.getParam(QStringLiteral("triggerMode")).toInt(),
             static_cast<int>(MvsImageSourceNode::SOFTWARE_TRIGGER));

    // JSON 往返：显式写入的 followFlowMode 原样恢复。
    const QJsonObject saved = node.toJson();
    QVERIFY(saved.contains(QStringLiteral("followFlowMode")));
    QCOMPARE(saved.value(QStringLiteral("followFlowMode")).toBool(true), false);
    MvsImageSourceNode restored;
    restored.fromJson(saved);
    QVERIFY(!restored.getParam(QStringLiteral("followFlowMode")).toBool());
    QCOMPARE(restored.getParam(QStringLiteral("triggerMode")).toInt(),
             static_cast<int>(MvsImageSourceNode::SOFTWARE_TRIGGER));

    // 旧方案（没有 followFlowMode 键）：载入后不跟随 FlowMode，保持节点自身 triggerMode。
    QJsonObject legacy = saved;
    legacy.remove(QStringLiteral("followFlowMode"));
    MvsImageSourceNode legacyNode;
    legacyNode.fromJson(legacy);
    QVERIFY2(!legacyNode.getParam(QStringLiteral("followFlowMode")).toBool(),
             "旧方案缺 followFlowMode 键时必须保持节点自身触发模式（兼容口径）");
    legacyNode.syncTriggerModeFromFlowMode(2);
    QCOMPARE(legacyNode.getParam(QStringLiteral("triggerMode")).toInt(),
             static_cast<int>(MvsImageSourceNode::SOFTWARE_TRIGGER));

    // 新方案显式 true：恢复跟随。
    QJsonObject modern = saved;
    modern.insert(QStringLiteral("followFlowMode"), true);
    MvsImageSourceNode modernNode;
    modernNode.fromJson(modern);
    QVERIFY(modernNode.getParam(QStringLiteral("followFlowMode")).toBool());

    // acquisitionMode：默认 1（SDK 回调入队，EXEC-201），0=同步拉帧回退，
    // 越界归一为 0，JSON 往返闭合（旧方案缺键也默认 1）。
    MvsImageSourceNode acq;
    QCOMPARE(acq.getParam(QStringLiteral("acquisitionMode")).toInt(), 1);
    acq.setParam(QStringLiteral("acquisitionMode"), 0);
    QCOMPARE(acq.getParam(QStringLiteral("acquisitionMode")).toInt(), 0);
    const QJsonObject acqJson = acq.toJson();
    QCOMPARE(acqJson.value(QStringLiteral("acquisitionMode")).toInt(-1), 0);
    MvsImageSourceNode acqRestored;
    acqRestored.fromJson(acqJson);
    QCOMPARE(acqRestored.getParam(QStringLiteral("acquisitionMode")).toInt(), 0);
    acq.setParam(QStringLiteral("acquisitionMode"), 1);
    QCOMPARE(acq.getParam(QStringLiteral("acquisitionMode")).toInt(), 1);
    acq.setParam(QStringLiteral("acquisitionMode"), 9);
    QCOMPARE(acq.getParam(QStringLiteral("acquisitionMode")).toInt(), 0);
    QJsonObject legacyAcq = acqJson;
    legacyAcq.remove(QStringLiteral("acquisitionMode"));
    MvsImageSourceNode legacyAcqNode;
    legacyAcqNode.fromJson(legacyAcq);
    QCOMPARE(legacyAcqNode.getParam(QStringLiteral("acquisitionMode")).toInt(), 0);   // 旧方案缺键保持同步拉帧
}

void NodeCoreTest::testMvsCallbackIngressQueue()
{
    // OP-040：SDK 回调入口——回调线程把借来的 SDK 缓冲复制成自有帧并入队；
    // 无效帧只计数不入队；入口队列容量 8，满则拒绝（由触发模式轮内上报判红）。
    MvsImageSourceNode node;
    QCOMPARE(node.ingressQueueStats().pushed, quint64(0));

    const unsigned char mono8[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    MV_FRAME_OUT_INFO_EX info;
    memset(&info, 0, sizeof(info));
    info.enPixelType = PixelType_Gvsp_Mono8;
    info.nWidth = 4;
    info.nHeight = 2;
    info.nFrameNum = 7;
    info.nFrameLen = sizeof(mono8);
    info.nHostTimeStamp = 1234;
    node.onSdkFrame(mono8, &info);
    auto stats = node.ingressQueueStats();
    QCOMPARE(stats.pushed, quint64(1));
    QCOMPARE(stats.depth, 1);
    QCOMPARE(stats.rejectedFull, quint64(0));

    // 不支持的像素格式：无效帧只计数，不入队、不占深度。
    MV_FRAME_OUT_INFO_EX bad = info;
    bad.enPixelType = PixelType_Gvsp_BayerRG8;
    bad.nFrameNum = 8;
    node.onSdkFrame(mono8, &bad);
    stats = node.ingressQueueStats();
    QCOMPARE(stats.pushed, quint64(1));
    QCOMPARE(stats.depth, 1);

    // 帧长度不足：同样按无效帧处理。
    MV_FRAME_OUT_INFO_EX shortFrame = info;
    shortFrame.nFrameLen = 4;
    shortFrame.nFrameNum = 9;
    node.onSdkFrame(mono8, &shortFrame);
    QCOMPARE(node.ingressQueueStats().pushed, quint64(1));

    // 填满容量 8：后续帧被拒绝并计入 rejectedFull（不得覆盖旧帧）。
    for (quint64 seq = 10; seq < 10 + 10; ++seq) {
        MV_FRAME_OUT_INFO_EX frameInfo = info;
        frameInfo.nFrameNum = static_cast<unsigned int>(seq);
        node.onSdkFrame(mono8, &frameInfo);
    }
    stats = node.ingressQueueStats();
    QCOMPARE(stats.pushed, quint64(8));
    QCOMPARE(stats.depth, 8);
    QCOMPARE(stats.rejectedFull, quint64(3));   // 10 帧里 7 帧入队、3 帧被满拒绝
    QCOMPARE(stats.taken + quint64(stats.depth), stats.pushed);
}

// VM Blob 形状度量：数值腿。守三条曾出错的契约：
//   ① 度量与 Blob 在图中的位置无关（轮廓坐标必须与质心同为全图坐标）；
//   ② 矩形度 = 连通域面积 / 最小外接矩形面积，矩形为 1；
//   ③ 主轴角度是二阶中心矩，与 box 角度是两项独立特征。
void NodeCoreTest::testBlobShapeMetricsVm()
{
    auto metricsFor = [](const cv::Mat &img) -> BlobShapeMetrics {
        cv::Mat labels, stats, centroids;
        cv::connectedComponentsWithStats(img, labels, stats, centroids, 8);
        if (stats.rows < 2)
            return BlobShapeMetrics();
        return OpencvBlobNode::measureShape(labels, 1, stats.ptr<int>(1),
                                           centroids.at<double>(1, 0),
                                           centroids.at<double>(1, 1));
    };
    auto rectAt = [](int ox, int oy) {
        cv::Mat img(400, 500, CV_8UC1, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(ox, oy, 40, 20), cv::Scalar(255), cv::FILLED);
        return img;
    };

    const BlobShapeMetrics m0 = metricsFor(rectAt(10, 10));
    const BlobShapeMetrics m1 = metricsFor(rectAt(200, 150));
    qInfo("blob-metrics: (10,10) circ=%.4f rect=%.4f bias=%.2f axis=%.2f box=%.2f",
          m0.circularity, m0.rectangularity, m0.centerBias, m0.axisAngle, m0.boxAngle);
    qInfo("blob-metrics: (200,150) circ=%.4f rect=%.4f bias=%.2f axis=%.2f box=%.2f",
          m1.circularity, m1.rectangularity, m1.centerBias, m1.axisAngle, m1.boxAngle);

    // ① 平移不变。修复前 findContours 无 offset：box.center 与轮廓点是子图坐标，
    //    而 centroids 是全图坐标 → 圆形度/质心偏移会随 Blob 位置变化。
    QVERIFY2(qAbs(m0.circularity - m1.circularity) < 1e-6,
             qPrintable(QStringLiteral("圆形度随位置变化：%1 vs %2")
                            .arg(m0.circularity).arg(m1.circularity)));
    QVERIFY2(qAbs(m0.rectangularity - m1.rectangularity) < 1e-6,
             "矩形度随位置变化");
    QVERIFY2(qAbs(m0.centerBias - m1.centerBias) < 1e-6,
             "质心偏移随位置变化");
    QVERIFY2(m1.centerBias < 1.5,
             qPrintable(QStringLiteral("矩形质心偏移应≈0，实际 %1（旧代码会是 hypot(200,150)≈250）")
                            .arg(m1.centerBias)));

    // ② 官方公式：矩形度 = 1；圆形度 0..1；角度落在 (-90, 90]
    QVERIFY2(qAbs(m0.rectangularity - 1.0) < 0.02,
             qPrintable(QStringLiteral("矩形块矩形度应≈1，实际 %1（+1 修正前小方块 >1 被 clamp）")
                            .arg(m0.rectangularity)));
    QVERIFY(m0.circularity > 0.0 && m0.circularity <= 1.0);
    QVERIFY(m0.axisAngle > -90.0 && m0.axisAngle <= 90.0);

    // ③ 倾斜长条：二阶矩主轴角度必须明显偏离 0
    cv::Mat bar(200, 200, CV_8UC1, cv::Scalar(0));
    cv::rectangle(bar, cv::Rect(50, 92, 100, 16), cv::Scalar(255), cv::FILLED);
    cv::Mat rotated;
    cv::warpAffine(bar, rotated,
                   cv::getRotationMatrix2D(cv::Point2f(100, 100), -30.0, 1.0), bar.size());
    const BlobShapeMetrics mr = metricsFor(rotated);
    qInfo("blob-metrics: rotated axis=%.2f box=%.2f", mr.axisAngle, mr.boxAngle);
    // warpAffine(-30°) 在图像里是视觉顺时针 30°；VM 口径「顺时针为正」，
    // 所以这里必须是 **+30** 而不是 -30，把符号约定一并锁死。
    QVERIFY2(mr.axisAngle > 20.0 && mr.axisAngle < 40.0,
             qPrintable(QStringLiteral("顺时针 30° 的二阶矩主轴角度应为 +30 左右，实际 %1")
                            .arg(mr.axisAngle)));

    // ④ 不对称形状：二阶矩主轴 ≠ box 角度（旧代码 c.axisAngle = sm.boxAngle 恒等）
    cv::Mat lshape(200, 200, CV_8UC1, cv::Scalar(0));
    cv::rectangle(lshape, cv::Rect(40, 40, 100, 20), cv::Scalar(255), cv::FILLED);
    cv::rectangle(lshape, cv::Rect(40, 40, 20, 90), cv::Scalar(255), cv::FILLED);
    const BlobShapeMetrics ml = metricsFor(lshape);
    qInfo("blob-metrics: L-shape axis=%.2f box=%.2f", ml.axisAngle, ml.boxAngle);
    QVERIFY2(qAbs(ml.axisAngle - ml.boxAngle) > 1.0,
             qPrintable(QStringLiteral("二阶中心矩主轴角度与 box 角度不应恒等：%1 vs %2")
                            .arg(ml.axisAngle).arg(ml.boxAngle)));
}

// WS-23：Blob 提速后二阶矩主轴角度必须与改动前（cv::moments(mask, true)）逐位一致。
// 旧实现直接调 cv::moments；新实现按行整数累计再按 OpenCV 同式合成中心矩。
// 这里对多种形状（矩形/旋转长条/L 形/圆/随机斑点/大块）逐项比对 measureShape 的 axisAngle
// 与用 cv::moments 独立算出的参考值，要求完全相等（不是近似）。
void NodeCoreTest::testBlobFastMomentsMatchesOpenCv()
{
    auto referenceAxis = [](const cv::Mat &labels, int label, const int *stat) -> double {
        const int x = stat[cv::CC_STAT_LEFT];
        const int y = stat[cv::CC_STAT_TOP];
        const int w = stat[cv::CC_STAT_WIDTH];
        const int h = stat[cv::CC_STAT_HEIGHT];
        cv::Mat mask;
        cv::compare(labels(cv::Rect(x, y, w, h)), cv::Scalar(label), mask, cv::CMP_EQ);
        const cv::Moments mu = cv::moments(mask, true);
        if (mu.m00 <= 0.0)
            return 0.0;
        double axis = 0.5 * std::atan2(2.0 * mu.mu11, mu.mu20 - mu.mu02) * 180.0 / CV_PI;
        while (axis <= -90.0) axis += 180.0;
        while (axis > 90.0) axis -= 180.0;
        return axis;
    };
    auto checkImage = [&](const cv::Mat &img, const char *what) {
        cv::Mat labels, stats, centroids;
        const int n = cv::connectedComponentsWithStats(img, labels, stats, centroids, 8);
        QVERIFY2(n >= 2, what);
        for (int i = 1; i < n; ++i) {
            const BlobShapeMetrics m = OpencvBlobNode::measureShape(
                labels, i, stats.ptr<int>(i), centroids.at<double>(i, 0),
                centroids.at<double>(i, 1));
            const double ref = referenceAxis(labels, i, stats.ptr<int>(i));
            QVERIFY2(m.axisAngle == ref,
                     qPrintable(QStringLiteral("%1 标签 %2 主轴角度不一致：新 %3 vs 旧 %4")
                                    .arg(QString::fromLatin1(what)).arg(i)
                                    .arg(m.axisAngle, 0, 'g', 17).arg(ref, 0, 'g', 17)));
        }
    };
    cv::Mat rect(200, 300, CV_8UC1, cv::Scalar(0));
    cv::rectangle(rect, cv::Rect(30, 40, 120, 60), cv::Scalar(255), cv::FILLED);
    checkImage(rect, "rect");

    cv::Mat bar(200, 200, CV_8UC1, cv::Scalar(0));
    cv::rectangle(bar, cv::Rect(50, 92, 100, 16), cv::Scalar(255), cv::FILLED);
    cv::Mat rotated;
    cv::warpAffine(bar, rotated,
                   cv::getRotationMatrix2D(cv::Point2f(100, 100), -30.0, 1.0), bar.size());
    checkImage(rotated, "rotated");

    cv::Mat lshape(200, 200, CV_8UC1, cv::Scalar(0));
    cv::rectangle(lshape, cv::Rect(40, 40, 100, 20), cv::Scalar(255), cv::FILLED);
    cv::rectangle(lshape, cv::Rect(40, 40, 20, 90), cv::Scalar(255), cv::FILLED);
    checkImage(lshape, "lshape");

    cv::Mat circle(240, 240, CV_8UC1, cv::Scalar(0));
    cv::circle(circle, cv::Point(120, 120), 70, cv::Scalar(255), cv::FILLED);
    checkImage(circle, "circle");

    cv::Mat blobs(300, 400, CV_8UC1, cv::Scalar(0));
    cv::RNG rng(20261228);
    for (int k = 0; k < 12; ++k) {
        const cv::Point c(rng.uniform(20, 380), rng.uniform(20, 280));
        cv::ellipse(blobs, c, cv::Size(rng.uniform(8, 40), rng.uniform(6, 30)),
                    rng.uniform(0.0, 180.0), 0, 360, cv::Scalar(255), cv::FILLED);
    }
    checkImage(blobs, "random-blobs");

    // 大块（接近基准夹具的整幅前景量级）：验证大 Blob 上仍逐位一致。
    cv::Mat big(1024, 1280, CV_8UC1, cv::Scalar(0));
    cv::rectangle(big, cv::Rect(100, 80, 1000, 800), cv::Scalar(255), cv::FILLED);
    cv::circle(big, cv::Point(600, 500), 200, cv::Scalar(255), cv::FILLED);
    checkImage(big, "big");
}

// VM 回归护栏：软阈值（相对）不整图前景、判红原因进结果表、位深不一致不破坏 ROI。
void NodeCoreTest::testVmRegressionGuards()
{
    // ① 软阈值（相对）：背景 100、目标 200，两侧尾部比例都设 0。
    //    旧代码左侧 cum>=0 立刻取 a=0、右侧 keep=total 把 b 压到最低灰度 →
    //    a==b 退化成硬阈值，整图变前景。修复后应只保留目标块。
    {
        OpencvBlobNode blob;
        blob.init();
        cv::Mat img(60, 60, CV_8UC1, cv::Scalar(100));
        cv::rectangle(img, cv::Rect(10, 10, 10, 10), cv::Scalar(200), cv::FILLED);
        blob.setParam(QStringLiteral("thresholdType"), 5);
        blob.setParam(QStringLiteral("softLeftRatio"), 0);
        blob.setParam(QStringLiteral("softRightRatio"), 0);
        blob.setParam(QStringLiteral("softLowRatio"), 40);
        blob.setParam(QStringLiteral("softHighRatio"), 60);
        blob.setParam(QStringLiteral("polarity"), 0);
        blob.setInputImage(OpencvUtil::matToImage(img));
        blob.run(false);
        const int cnt = blob.getParam(QStringLiteral("blobCount")).toInt();
        const double area = blob.getParam(QStringLiteral("maxBlobArea")).toDouble();
        qInfo("soft-relative: count=%d maxArea=%.0f", cnt, area);
        QVERIFY2(area < 3600.0,
                 qPrintable(QStringLiteral("背景不应被整片判成前景，最大 Blob 面积 %1").arg(area)));
    }

    // ② 判红原因必须同时写进 lastError（结果表/失败轮只认该键或 *Note 结尾键）
    {
        OpencvBlobNode blob;
        blob.init();
        blob.setParam(QStringLiteral("thresholdType"), 1);
        blob.setParam(QStringLiteral("lowThreshold"), 150);
        blob.setParam(QStringLiteral("polarity"), 0);
        blob.setParam(QStringLiteral("blobNumLimitEnable"), true);
        blob.setParam(QStringLiteral("blobNumLimitLow"), 2);
        blob.setParam(QStringLiteral("blobNumLimitHigh"), 3);
        cv::Mat img(60, 60, CV_8UC1, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(10, 10, 20, 20), cv::Scalar(200), cv::FILLED);
        blob.setInputImage(OpencvUtil::matToImage(img));
        blob.run(false);
        const bool ok = blob.getParam(QStringLiteral("moduleStatus")).toBool();
        const QString reason = blob.getParam(QStringLiteral("lastError")).toString();
        qInfo("judge-reason: ok=%d reason=%s", int(ok), qPrintable(reason));
        QVERIFY2(!ok, "只有 1 个 Blob、数量下限 2，应判红");
        QVERIFY2(reason.contains(QStringLiteral("Blob 数量")),
                 qPrintable(QStringLiteral("lastError 未带判红原因：%1").arg(reason)));
    }

    // ③ keepOriginalOutside：16 位原图 + 8 位处理图，ROI 内已处理数据不能被冲掉
    {
        cv::Mat src16(10, 10, CV_16UC1, cv::Scalar(4096));
        cv::Mat proc = cv::Mat::zeros(10, 10, CV_8UC1);
        proc(cv::Rect(2, 2, 5, 5)).setTo(200);
        cv::Mat allowed = cv::Mat::zeros(10, 10, CV_8UC1);
        allowed(cv::Rect(2, 2, 5, 5)).setTo(255);
        OpencvUtil::keepOriginalOutside(proc, src16, allowed);
        QCOMPARE(proc.type(), CV_8UC1);
        QCOMPARE(int(proc.at<uchar>(4, 4)), 200);
        QCOMPARE(int(proc.at<uchar>(0, 0)), 16);   // 4096 / 256
    }
}

// VM Blob 剩余四项：像素超界 / 最大内接矩形输出数量 / 轮廓输出使能 / Blob 图像输出。
void NodeCoreTest::testBlobVmOutputAndBoundary()
{
    auto makeImg = []() {
        cv::Mat img(60, 80, CV_8UC1, cv::Scalar(0));
        cv::rectangle(img, cv::Rect(0, 20, 12, 12), cv::Scalar(255), cv::FILLED);   // 贴左边缘
        cv::rectangle(img, cv::Rect(40, 20, 20, 20), cv::Scalar(255), cv::FILLED);  // 居中
        return img;
    };
    auto baseSetup = [&makeImg](OpencvBlobNode &b) {
        b.init();
        b.setParam(QStringLiteral("thresholdType"), 1);
        b.setParam(QStringLiteral("lowThreshold"), 150);
        b.setParam(QStringLiteral("polarity"), 0);
        b.setParam(QStringLiteral("selectByArea"), false);
        b.setParam(QStringLiteral("okWhenNumIsZero"), true);
        b.setInputImage(OpencvUtil::matToImage(makeImg()));
    };
    auto outGray = [](OpencvBlobNode &b) -> cv::Mat {
        auto obj = b.getOutputData(1);
        if (!obj || !obj->getImage().IsInitialized())
            return cv::Mat();
        cv::Mat m = OpencvUtil::imageToMat(ImageFrame(obj->getImage()));
        if (m.channels() == 3)
            cv::cvtColor(m, m, cv::COLOR_BGR2GRAY);
        return m;
    };

    // ① 像素超界：关闭时两个都在；开启且阈值 0 时贴左边缘的 Blob 被删除
    {
        OpencvBlobNode b;
        baseSetup(b);
        b.run(false);
        QCOMPARE(b.getParam(QStringLiteral("blobCount")).toInt(), 2);
    }
    {
        OpencvBlobNode b;
        baseSetup(b);
        b.setParam(QStringLiteral("boundaryPixelEnable"), true);
        b.setParam(QStringLiteral("maxBoundaryPixels"), 0);
        b.run(false);
        const int cnt = b.getParam(QStringLiteral("blobCount")).toInt();
        const double cx = b.getParam(QStringLiteral("maxBlobCentroidCol")).toDouble();
        qInfo("boundary-pixel: count=%d maxBlobCx=%.1f", cnt, cx);
        QCOMPARE(cnt, 1);
        QVERIFY2(cx > 30.0,
                 qPrintable(QStringLiteral("剩下的应是居中的 Blob，实际质心 x=%1").arg(cx)));
    }

    // ② 最大内接矩形输出数量：20×20 实心块的最大内接矩形就是 20×20
    {
        OpencvBlobNode b;
        baseSetup(b);
        b.setParam(QStringLiteral("maxInscribedRectCount"), 1);
        b.run(false);
        const QString s = b.getParam(QStringLiteral("inscribedRects")).toString();
        qInfo("inscribed-rects: %s", qPrintable(s));
        QVERIFY2(s.contains(QStringLiteral(",20,20,0")),
                 qPrintable(QStringLiteral("内接矩形应含 20×20，实际 %1").arg(s)));
    }

    // ③ 轮廓输出使能：开启后标记图上出现轮廓白线（255），关闭时只有填色（<=40）
    {
        OpencvBlobNode off;
        baseSetup(off);
        off.run(false);
        cv::Mat mOff = outGray(off);
        QVERIFY(!mOff.empty());
        double mxOff = 0.0;
        cv::minMaxLoc(mOff, nullptr, &mxOff);

        OpencvBlobNode on;
        baseSetup(on);
        on.setParam(QStringLiteral("contourOutputEnable"), true);
        on.run(false);
        cv::Mat mOn = outGray(on);
        QVERIFY(!mOn.empty());
        double mxOn = 0.0;
        cv::minMaxLoc(mOn, nullptr, &mxOn);
        qInfo("contour-output: maxOff=%.0f maxOn=%.0f", mxOff, mxOn);
        QVERIFY2(mxOff < 255.0, "轮廓关闭时标记图不应有 255 轮廓线");
        QVERIFY2(mxOn > 250.0, "轮廓开启后标记图应有 255 轮廓线");
    }

    // ④ Blob 图像输出：关闭后端口 1 不再带图
    {
        OpencvBlobNode b;
        baseSetup(b);
        b.setParam(QStringLiteral("blobImageOutput"), false);
        b.run(false);
        cv::Mat m = outGray(b);
        QVERIFY2(m.empty(), "Blob 图像输出关闭后不应再产出标记图");
    }
}

// VM Blob「模块结果」展示口径：官方字段顺序、配置参数不混入、逐斑点数组与分组一一对应。
void NodeCoreTest::testBlobResultDisplaySpec()
{
    OpencvBlobNode blob;
    blob.init();

    // ① 规范：模块级 4 项 + 18 项逐斑点（斑点%1）+ 5 项检测区域，且不含任何配置键
    const QVector<NodeResultField> spec = blob.resultDisplayFields();
    QCOMPARE(int(spec.size()), 27);
    QCOMPARE(spec.at(0).key, QStringLiteral("elapsedMs"));
    QCOMPARE(spec.at(0).label, QStringLiteral("耗时"));
    QCOMPARE(spec.at(0).unit, QStringLiteral("ms"));
    QCOMPARE(spec.at(1).key, QStringLiteral("moduleStatus"));
    QCOMPARE(spec.at(1).label, QStringLiteral("模块状态"));
    QCOMPARE(spec.at(2).key, QStringLiteral("blobCount"));
    QCOMPARE(spec.at(2).label, QStringLiteral("Blob个数"));
    QCOMPARE(spec.at(3).key, QStringLiteral("totalBlobArea"));
    QCOMPARE(spec.at(3).label, QStringLiteral("总面积"));
    QCOMPARE(spec.at(4).key, QStringLiteral("blobStatuses"));
    for (int i = 4; i < 22; ++i)   // 4 个模块级 + 18 个逐斑点，之后是 5 个检测区域字段
        QCOMPARE(spec.at(i).group, QStringLiteral("斑点%1"));
    for (const NodeResultField &f : spec) {
        QVERIFY2(f.key != QStringLiteral("thresholdType")
                     && f.key != QStringLiteral("lowThreshold")
                     && f.key != QStringLiteral("roiRectRow")
                     && f.key != QStringLiteral("showBlobBox"),
                 qPrintable(QStringLiteral("配置参数混进了模块结果规范：%1").arg(f.key)));
    }

    // ② 逐斑点数组：两张横放矩形（20×10 与 10×10），不排序 ⇒ 数组顺序 = 连通域标签顺序
    cv::Mat img(60, 60, CV_8UC1, cv::Scalar(0));
    cv::rectangle(img, cv::Rect(10, 10, 20, 10), cv::Scalar(255), cv::FILLED);
    cv::rectangle(img, cv::Rect(40, 20, 10, 10), cv::Scalar(255), cv::FILLED);
    blob.setParam(QStringLiteral("thresholdType"), 1);
    blob.setParam(QStringLiteral("lowThreshold"), 150);
    blob.setParam(QStringLiteral("polarity"), 0);
    blob.setParam(QStringLiteral("sortMode"), 2);   // 不排序
    blob.setInputImage(OpencvUtil::matToImage(img));
    blob.run(false);
    QVERIFY2(blob.getParam(QStringLiteral("moduleStatus")).toBool(), "Blob 用例执行失败");
    QCOMPARE(blob.getParam(QStringLiteral("blobCount")).toInt(), 2);
    QCOMPARE(blob.getParam(QStringLiteral("totalBlobArea")).toDouble(), 300.0);

    auto text = [&blob](const char *key) {
        return blob.getParam(QString::fromLatin1(key)).toString();
    };
    QCOMPARE(text("blobStatuses"), QStringLiteral("1,1"));
    QCOMPARE(text("blobAreas"), QStringLiteral("200,100"));
    QCOMPARE(text("blobCentroids"), QStringLiteral("19.50,14.50;44.50,24.50"));
    QCOMPARE(text("blobCentroidXs"), QStringLiteral("19.50,44.50"));
    QCOMPARE(text("blobCentroidYs"), QStringLiteral("14.50,24.50"));
    QCOMPARE(text("blobBboxCenterXs"), QStringLiteral("19.50,44.50"));
    QCOMPARE(text("blobBboxCenterYs"), QStringLiteral("14.50,24.50"));
    QCOMPARE(text("blobBboxWidths"), QStringLiteral("20,10"));
    QCOMPARE(text("blobBboxHeights"), QStringLiteral("10,10"));
    QCOMPARE(text("blobRectangularities"), QStringLiteral("1.0000,1.0000"));

    auto numbers = [&text](const char *key) {
        QVector<double> out;
        const QStringList parts =
            text(key).split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (const QString &p : parts)
            out.push_back(p.toDouble());
        return out;
    };
    const QVector<double> perimeters = numbers("blobPerimeters");
    const QVector<double> longAxes = numbers("blobLongAxes");
    const QVector<double> shortAxes = numbers("blobShortAxes");
    const QVector<double> angles = numbers("blobBoxAngles");
    QCOMPARE(int(perimeters.size()), 2);
    QCOMPARE(int(longAxes.size()), 2);
    QCOMPARE(int(shortAxes.size()), 2);
    QCOMPARE(int(angles.size()), 2);
    QVERIFY2(perimeters.at(0) > 50.0 && perimeters.at(0) < 65.0,
             qPrintable(QStringLiteral("20×10 矩形周长异常：%1").arg(perimeters.at(0))));
    QVERIFY2(longAxes.at(0) > 18.0 && longAxes.at(0) < 21.0
                 && shortAxes.at(0) > 8.0 && shortAxes.at(0) < 11.0,
             qPrintable(QStringLiteral("20×10 长短轴异常：%1/%2")
                            .arg(longAxes.at(0)).arg(shortAxes.at(0))));
    for (double a : angles)
        QVERIFY2(a >= -90.0 && a <= 90.0,
                 qPrintable(QStringLiteral("角度越界（应 (-90,90]）：%1").arg(a)));
    QVERIFY2(qAbs(longAxes.at(1) - 9.0) < 1.5 && qAbs(shortAxes.at(1) - 9.0) < 1.5,
             qPrintable(QStringLiteral("10×10 长短轴异常：%1/%2")
                            .arg(longAxes.at(1)).arg(shortAxes.at(1))));
}

// 其余算子的「模块结果」最低口径：HalconNode 默认 耗时/模块状态(+矩形 ROI 检测区域)，
// 测量/识别类算子在默认口径上追加自己的结果字段；配置参数一律不出现。
void NodeCoreTest::testRemainingResultDisplaySpecs()
{
    auto containsKey = [](const QVector<NodeResultField> &fields, const QString &key) {
        for (const NodeResultField &f : fields) {
            if (f.key == key)
                return true;
        }
        return false;
    };

    // ① 默认口径：矩形 ROI 图像算子 = 7 项；无 ROI = 2 项
    BlurNode blur;
    blur.init();
    const QVector<NodeResultField> blurSpec = blur.resultDisplayFields();
    QCOMPARE(int(blurSpec.size()), 7);
    QCOMPARE(blurSpec.at(0).key, QStringLiteral("elapsedMs"));
    QCOMPARE(blurSpec.at(1).key, QStringLiteral("moduleStatus"));
    QCOMPARE(blurSpec.at(2).key, QStringLiteral("roiCenterX"));
    QCOMPARE(blurSpec.at(6).key, QStringLiteral("roiAngle"));
    QVERIFY2(!containsKey(blurSpec, QStringLiteral("gaussKernelSize")),
             "Blur 配置参数混进了结果规范");

    MirrorNode mirror;
    mirror.init();
    QCOMPARE(int(mirror.resultDisplayFields().size()), 2);

    // ② 灰度统计：结果字段 + 数值腿
    OpencvPixelStatsNode stats;
    stats.init();
    const QVector<NodeResultField> statsSpec = stats.resultDisplayFields();
    QCOMPARE(int(statsSpec.size()), 5);
    QCOMPARE(statsSpec.at(2).key, QStringLiteral("minGray"));
    QCOMPARE(statsSpec.at(4).key, QStringLiteral("meanGray"));
    QVERIFY2(containsKey(statsSpec, QStringLiteral("minGray")), "灰度统计规范缺少 minGray");
    {
        cv::Mat gray(10, 10, CV_8UC1, cv::Scalar(0));
        gray(cv::Rect(5, 0, 5, 10)).setTo(cv::Scalar(255));
        stats.setInputImage(OpencvUtil::matToImage(gray));
        stats.run(false);
        QVERIFY2(stats.getParam(QStringLiteral("moduleStatus")).toBool(), "灰度统计执行失败");
        QCOMPARE(stats.getParam(QStringLiteral("minGray")).toDouble(), 0.0);
        QCOMPARE(stats.getParam(QStringLiteral("maxGray")).toDouble(), 255.0);
        QCOMPARE(stats.getParam(QStringLiteral("meanGray")).toDouble(), 127.5);
    }

    // ③ 角度测量：默认两条线（竖直 + 45° 斜线）→ 夹角 45°
    OpencvAngleNode angle;
    angle.init();
    const QVector<NodeResultField> angleSpec = angle.resultDisplayFields();
    QCOMPARE(int(angleSpec.size()), 12);
    QVERIFY2(containsKey(angleSpec, QStringLiteral("angle")), "角度规范缺少夹角");
    QVERIFY2(containsKey(angleSpec, QStringLiteral("parallel")), "角度规范缺少平行标记");
    angle.run(false);
    QVERIFY2(angle.getParam(QStringLiteral("moduleStatus")).toBool(), "角度测量执行失败");
    QVERIFY2(qAbs(angle.getParam(QStringLiteral("angle")).toDouble() - 45.0) < 1e-6,
             qPrintable(QStringLiteral("默认夹角应为 45°，实际 %1")
                            .arg(angle.getParam(QStringLiteral("angle")).toDouble())));

    // ④ 边缘检测 / 拟合 / 识别类：字段数量与关键键
    OpencvEdgeNode edge;
    edge.init();
    const QVector<NodeResultField> edgeSpec = edge.resultDisplayFields();
    QCOMPARE(int(edgeSpec.size()), 3);
    QCOMPARE(edgeSpec.at(2).key, QStringLiteral("edgePixels"));

    OpencvFitLineNode fitLine;
    fitLine.init();
    const QVector<NodeResultField> fitLineSpec = fitLine.resultDisplayFields();
    QCOMPARE(int(fitLineSpec.size()), 14);
    QVERIFY2(containsKey(fitLineSpec, QStringLiteral("fitAngle")), "直线拟合规范缺少角度");
    QVERIFY2(containsKey(fitLineSpec, QStringLiteral("fitInputCount")), "直线拟合规范缺少拟合点数");
    QVERIFY2(containsKey(fitLineSpec, QStringLiteral("fitResidual")), "直线拟合规范缺少残差");
    QVERIFY2(containsKey(fitLineSpec, QStringLiteral("fitStatus")), "直线拟合规范缺少拟合状态");
    QVERIFY2(containsKey(fitLineSpec, QStringLiteral("fitMatchedCount")), "直线拟合规范缺少匹配点数");

    OpencvFitCircleNode fitCircle;
    fitCircle.init();
    const QVector<NodeResultField> fitCircleSpec = fitCircle.resultDisplayFields();
    QCOMPARE(int(fitCircleSpec.size()), 16);
    QVERIFY2(containsKey(fitCircleSpec, QStringLiteral("fitRadius")), "圆拟合规范缺少半径");
    QVERIFY2(containsKey(fitCircleSpec, QStringLiteral("fitResidual")), "圆拟合规范缺少残差");
    QVERIFY2(containsKey(fitCircleSpec, QStringLiteral("fitStartAngle")), "圆拟合规范缺少起始角度");
    QVERIFY2(containsKey(fitCircleSpec, QStringLiteral("fitAngleRange")), "圆拟合规范缺少角度范围");

    OpencvQrNode qr;
    qr.init();
    const QVector<NodeResultField> qrSpec = qr.resultDisplayFields();
    QCOMPARE(int(qrSpec.size()), 4);
    QCOMPARE(qrSpec.at(2).key, QStringLiteral("qrText"));
    QCOMPARE(qrSpec.at(3).key, QStringLiteral("decodeCount"));

    OpencvClassifyNode classify;
    classify.init();
    const QVector<NodeResultField> classifySpec = classify.resultDisplayFields();
    QCOMPARE(int(classifySpec.size()), 5);
    QCOMPARE(classifySpec.at(2).key, QStringLiteral("classId"));
    QCOMPARE(classifySpec.at(4).key, QStringLiteral("confidence"));

    OpencvDefectNode defect;
    defect.init();
    const QVector<NodeResultField> defectSpec = defect.resultDisplayFields();
    QCOMPARE(int(defectSpec.size()), 9);
    QCOMPARE(defectSpec.at(7).key, QStringLiteral("defectCount"));
    QCOMPARE(defectSpec.at(8).key, QStringLiteral("defectArea"));

    OpencvFeatureMatchNode feature;
    feature.init();
    const QVector<NodeResultField> featureSpec = feature.resultDisplayFields();
    QCOMPARE(int(featureSpec.size()), 11);
    QVERIFY2(containsKey(featureSpec, QStringLiteral("matchScore")), "特征匹配规范缺少分数");
    QVERIFY2(containsKey(featureSpec, QStringLiteral("inlierCount")), "特征匹配规范缺少内点数");

    // ⑤ 识别 / 深度学习 / 标定 / 跟踪类：字段数量与关键键
    ZxingBarcodeNode zxing;
    zxing.init();
    const QVector<NodeResultField> zxingSpec = zxing.resultDisplayFields();
    QCOMPARE(int(zxingSpec.size()), 4);
    QCOMPARE(zxingSpec.at(2).key, QStringLiteral("barcodeText"));
    QCOMPARE(zxingSpec.at(3).key, QStringLiteral("barcodeFormat"));

    TesseractOcrNode tess;
    tess.init();
    const QVector<NodeResultField> tessSpec = tess.resultDisplayFields();
    QCOMPARE(int(tessSpec.size()), 7);
    QCOMPARE(tessSpec.at(2).key, QStringLiteral("ocrText"));
    QCOMPARE(tessSpec.at(6).key, QStringLiteral("ocrWordCount"));

    DeepOcrNode deepOcr;
    deepOcr.init();
    const QVector<NodeResultField> deepOcrSpec = deepOcr.resultDisplayFields();
    QCOMPARE(int(deepOcrSpec.size()), 7);
    QVERIFY2(containsKey(deepOcrSpec, QStringLiteral("ocrConfidence")),
             "DeepOCR 规范缺少置信度");

    DnnInferNode dnnInfer;
    dnnInfer.init();
    const QVector<NodeResultField> dnnInferSpec = dnnInfer.resultDisplayFields();
    QCOMPARE(int(dnnInferSpec.size()), 6);
    QCOMPARE(dnnInferSpec.at(2).key, QStringLiteral("topClass"));
    QCOMPARE(dnnInferSpec.at(5).key, QStringLiteral("topKClasses"));

    DnnDetectNode dnnDetect;
    dnnDetect.init();
    const QVector<NodeResultField> dnnDetectSpec = dnnDetect.resultDisplayFields();
    QCOMPARE(int(dnnDetectSpec.size()), 3);
    QCOMPARE(dnnDetectSpec.at(2).key, QStringLiteral("detCount"));

    DnnSegmentNode dnnSegment;
    dnnSegment.init();
    const QVector<NodeResultField> dnnSegmentSpec = dnnSegment.resultDisplayFields();
    QCOMPARE(int(dnnSegmentSpec.size()), 5);
    QCOMPARE(dnnSegmentSpec.at(2).key, QStringLiteral("segmentCount"));
    QCOMPARE(dnnSegmentSpec.at(4).key, QStringLiteral("sigmoidApplied"));

    AnomalyDetectNode anomaly;
    anomaly.init();
    const QVector<NodeResultField> anomalySpec = anomaly.resultDisplayFields();
    QCOMPARE(int(anomalySpec.size()), 12);   // 7 公共（含矩形 ROI）+ 5 异常统计
    QCOMPARE(anomalySpec.at(7).key, QStringLiteral("anomalyCount"));
    QCOMPARE(anomalySpec.at(11).key, QStringLiteral("sampleCount"));

    ObjectCountingNode counting;
    counting.init();
    const QVector<NodeResultField> countingSpec = counting.resultDisplayFields();
    QCOMPARE(int(countingSpec.size()), 5);
    QCOMPARE(countingSpec.at(2).key, QStringLiteral("totalCount"));
    QCOMPARE(countingSpec.at(4).key, QStringLiteral("activeTracks"));

    OpencvTrainClassifierNode train;
    train.init();
    const QVector<NodeResultField> trainSpec = train.resultDisplayFields();
    QCOMPARE(int(trainSpec.size()), 6);
    QCOMPARE(trainSpec.at(2).key, QStringLiteral("trainStatus"));
    QCOMPARE(trainSpec.at(5).key, QStringLiteral("featDim"));

    OpencvCalibNode calib;
    calib.init();
    const QVector<NodeResultField> calibSpec = calib.resultDisplayFields();
    QCOMPARE(int(calibSpec.size()), 14);
    QCOMPARE(calibSpec.at(2).key, QStringLiteral("calibrated"));
    QCOMPARE(calibSpec.at(13).key, QStringLiteral("calibP2"));

    OpencvTrackNode track;
    track.init();
    const QVector<NodeResultField> trackSpec = track.resultDisplayFields();
    QCOMPARE(int(trackSpec.size()), 6);
    QCOMPARE(trackSpec.at(2).key, QStringLiteral("trackCol"));
    QCOMPARE(trackSpec.at(5).key, QStringLiteral("trackLost"));

    FeatureSearchNode featureSearch;
    featureSearch.init();
    const QVector<NodeResultField> searchSpec = featureSearch.resultDisplayFields();
    QCOMPARE(int(searchSpec.size()), 7);
    QCOMPARE(searchSpec.at(2).key, QStringLiteral("hitCount"));
    QCOMPARE(searchSpec.at(6).key, QStringLiteral("topInliers"));
}


// VM 卡尺工具（IMVSCaliperModu）对齐：滤波尺寸 / 边缘1极性 / 排序方式 / 越界填充。
// 官方工作流：投影 → 一维差分滤波（滤波核可调）→ 局部极值 → 得分 → 亚像素边缘点。
void NodeCoreTest::testCaliperVmParams()
{
    auto baseImg = []() {
        cv::Mat img(200, 200, CV_8UC1, cv::Scalar(50));
        cv::rectangle(img, cv::Rect(90, 0, 20, 200), cv::Scalar(200), cv::FILLED);
        return img;
    };
    // 卡尺线竖直 (col=100, row 50..150)，法线水平 → 剖面依次跨过 x=90 / x=110 两条边缘
    auto setup = [](OpencvCaliperNode &c, const cv::Mat &img, double col) {
        c.init();
        c.setParam(QStringLiteral("row1"), 50.0);
        c.setParam(QStringLiteral("col1"), col);
        c.setParam(QStringLiteral("row2"), 150.0);
        c.setParam(QStringLiteral("col2"), col);
        c.setParam(QStringLiteral("halfWidth"), 30);
        c.setParam(QStringLiteral("step"), 5.0);
        // 阈值 60：真实阶跃 150 一定能过；随机噪声在 k=1 下相邻差常过 60，
        // 大核把噪声平均后梯度幅值降下来就过不了 —— 正是 VM「滤波尺寸 + 边缘阈值」的配合。
        c.setParam(QStringLiteral("threshold"), 60.0);
        // VM 默认 EdgeMode=1（边缘对）、最大结果数=1；本用例主体按单边缘 + 全量输出
        c.setParam(QStringLiteral("edgeMode"), 0);
        c.setParam(QStringLiteral("maxCount"), 1000);
        c.setInputImage(OpencvUtil::matToImage(img));
    };
    auto firstPoint = [](OpencvCaliperNode &c) -> QPointF {
        auto obj = c.getOutputData(1);
        if (!obj)
            return QPointF();
        const MeasureResult r = obj->getMeasureResult();
        if (r.extraValues.size() < 2)
            return QPointF();
        return QPointF(r.extraValues[0], r.extraValues[1]);
    };

    // ① 滤波尺寸：加固定椒盐噪声后，大核应比一阶差分更少报伪边缘
    {
        cv::Mat noisy = baseImg();
        cv::RNG rng(12345);
        for (int i = 0; i < 400; ++i) {
            const int y = rng.uniform(0, noisy.rows);
            const int x = rng.uniform(60, 140);
            noisy.at<uchar>(y, x) = static_cast<uchar>(rng.uniform(0, 256));
        }
        OpencvCaliperNode c1;
        setup(c1, noisy, 100.0);
        c1.setParam(QStringLiteral("filterSize"), 1);
        c1.run(false);
        const int n1 = c1.getParam(QStringLiteral("edgeCount")).toInt();

        OpencvCaliperNode c5;
        setup(c5, noisy, 100.0);
        c5.setParam(QStringLiteral("filterSize"), 5);
        c5.run(false);
        const int n5 = c5.getParam(QStringLiteral("edgeCount")).toInt();
        qInfo("caliper-filter: size1=%d size5=%d", n1, n5);
        QVERIFY2(n1 > 0, "噪声图上一阶差分应能报出边缘");
        QVERIFY2(n5 < n1,
                 qPrintable(QStringLiteral("滤波核 5 应抑制噪声伪边缘：%1 vs %2").arg(n5).arg(n1)));
        // 21 个剖面 × 亮带 2 条边 = 42 条真实边缘；大核不能把它们也滤掉
        QVERIFY2(n5 >= 42,
                 qPrintable(QStringLiteral("滤波核 5 不应丢掉真实边缘，实际只剩 %1 条").arg(n5)));
    }

    // ② 边缘1极性（边对模式）：约束第二条边后，边对数应明显变化
    //    VM 枚举索引与官方 UI 顺序一致：0=从黑到白、1=从白到黑、2=任意极性
    {
        OpencvCaliperNode any;
        setup(any, baseImg(), 100.0);
        any.setParam(QStringLiteral("edgeMode"), 1);
        any.setParam(QStringLiteral("edge1Polarity"), 2);
        any.run(false);
        const int nAny = any.getParam(QStringLiteral("pairCount")).toInt();

        OpencvCaliperNode restricted;
        setup(restricted, baseImg(), 100.0);
        restricted.setParam(QStringLiteral("edgeMode"), 1);
        restricted.setParam(QStringLiteral("edge1Polarity"), 0);
        restricted.run(false);
        const int nP1 = restricted.getParam(QStringLiteral("pairCount")).toInt();

        OpencvCaliperNode restricted2;
        setup(restricted2, baseImg(), 100.0);
        restricted2.setParam(QStringLiteral("edgeMode"), 1);
        restricted2.setParam(QStringLiteral("edge1Polarity"), 1);
        restricted2.run(false);
        const int nP2 = restricted2.getParam(QStringLiteral("pairCount")).toInt();
        qInfo("caliper-edge1-polarity: any=%d p1=%d p2=%d", nAny, nP1, nP2);
        QVERIFY2(nAny > 0, "亮带应能配出边对");
        QVERIFY2(nP1 == 0 || nP2 == 0,
                 "第二边是固定极性，两个互斥的 edge1Polarity 不应同时配出边对");
        QVERIFY2(nP1 + nP2 == nAny,
                 qPrintable(QStringLiteral("两种极性应互补覆盖全部边对：%1 + %2 vs %3")
                                .arg(nP1).arg(nP2).arg(nAny)));
    }

    // ③ 排序方式：方向逆向应把输出点序反过来
    {
        OpencvCaliperNode fwd;
        setup(fwd, baseImg(), 100.0);
        fwd.setParam(QStringLiteral("sortType"), 0);
        fwd.run(false);
        const QPointF p0 = firstPoint(fwd);

        OpencvCaliperNode rev;
        setup(rev, baseImg(), 100.0);
        rev.setParam(QStringLiteral("sortType"), 3);
        rev.run(false);
        const QPointF p3 = firstPoint(rev);
        qInfo("caliper-sort: forward=(%.1f,%.1f) reverse=(%.1f,%.1f)",
              p0.x(), p0.y(), p3.x(), p3.y());
        QVERIFY2(qAbs(p0.y() - p3.y()) > 1.0 || qAbs(p0.x() - p3.x()) > 1.0,
                 "方向逆向应让首个输出点变成原来的最后一个");
    }

    // ④ 越界填充：卡尺靠图像左边缘、剖面大量越界，均匀亮背景不应产生伪边缘
    {
        cv::Mat flat(200, 200, CV_8UC1, cv::Scalar(180));
        OpencvCaliperNode c;
        setup(c, flat, 5.0);          // 剖面 x 从 -25 到 35
        c.run(false);
        const int n = c.getParam(QStringLiteral("edgeCount")).toInt();
        qInfo("caliper-border: edgeCount=%d", n);
        QVERIFY2(n == 0,
                 qPrintable(QStringLiteral("边界复制后均匀亮背景不应凭空出现边缘，实际 %1 条").arg(n)));
    }
}

// VM 卡尺步骤6「极值点评分」+「边缘对宽度」语义：
// 官方「期望输出的边缘对的像素间距尺寸……单独调节该参数无法直接筛选出期望的边缘对，
// 仅当……计分方式开启时……作为计分因子的缩放因子使用」。
void NodeCoreTest::testCaliperScoring()
{
    auto makeImg = []() {
        cv::Mat m(200, 300, CV_8UC1, cv::Scalar(50));
        cv::rectangle(m, cv::Rect(90, 0, 20, 200), cv::Scalar(200), cv::FILLED);   // 宽 20
        cv::rectangle(m, cv::Rect(200, 0, 15, 200), cv::Scalar(200), cv::FILLED);  // 宽 15
        return m;
    };
    // 卡尺竖直 col=150、法线水平，剖面 x∈[50,250] 同时跨过两条亮带
    auto setup = [&makeImg](OpencvCaliperNode &c) {
        c.init();
        c.setParam(QStringLiteral("row1"), 50.0);
        c.setParam(QStringLiteral("col1"), 150.0);
        c.setParam(QStringLiteral("row2"), 150.0);
        c.setParam(QStringLiteral("col2"), 150.0);
        c.setParam(QStringLiteral("halfWidth"), 100);
        c.setParam(QStringLiteral("step"), 20.0);
        c.setParam(QStringLiteral("threshold"), 40.0);
        c.setParam(QStringLiteral("edgeMode"), 1);
        c.setParam(QStringLiteral("maxCount"), 1000);
        // 每个子用例只启用自己验证的计分项，避免默认「间距差」干扰
        c.setParam(QStringLiteral("scoreSpacingDiff"), false);
        c.setParam(QStringLiteral("scoreContrast"), false);
        c.setParam(QStringLiteral("scorePairContrast"), false);
        c.setInputImage(OpencvUtil::matToImage(makeImg()));
    };
    auto widths = [](OpencvCaliperNode &c) -> QVector<double> {
        QVector<double> w;
        auto obj = c.getOutputData(3);
        if (!obj)
            return w;
        const MeasureResult r = obj->getMeasureResult();
        for (int i = 4; i < r.extraValues.size(); i += 5)
            w.append(r.extraValues[i]);
        return w;
    };
    auto scores = [](OpencvCaliperNode &c) -> QVector<double> {
        QVector<double> v;
        const QStringList parts =
            c.getParam(QStringLiteral("edgeScores")).toString()
                .split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (const QString &s : parts)
            v.append(s.toDouble());
        return v;
    };
    auto hasWidthNear = [](const QVector<double> &w, double target) -> bool {
        for (double v : w)
            if (qAbs(v - target) <= 1.5)
                return true;
        return false;
    };

    // ① 默认（计分全关）：两种宽度的边对都在，分数退化为对比度归一化 → 全相等
    {
        OpencvCaliperNode c;
        setup(c);
        c.run(false);
        const QVector<double> w = widths(c);
        const QVector<double> s = scores(c);
        qInfo("caliper-score default: pairs=%d w20=%d w15=%d avgScore=%.4f",
              w.size(), int(hasWidthNear(w, 20.0)), int(hasWidthNear(w, 15.0)),
              c.getParam(QStringLiteral("avgScore")).toDouble());
        QVERIFY2(hasWidthNear(w, 20.0) && hasWidthNear(w, 15.0),
                 "默认不应按宽度筛选边对");
        QVERIFY2(s.size() == w.size(), "每个边对都应有一条分数");
        QVERIFY2(qAbs(s.first() - s.last()) < 1e-6,
                 "无计分项时分数只由对比度决定，两条亮带对比度相同 ⇒ 分数应相等");
    }

    // ② 启用间距差计分 + 边缘对宽度 20：宽度 20 的边对分数更高。
    //    间距差输入 = |(距离−宽度)/宽度|，远距离候选偏差大、得分低，不会被选中。
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("expectedPairWidth"), 20.0);
        c.setParam(QStringLiteral("scoreSpacingDiff"), true);
        c.run(false);
        const QVector<double> w = widths(c);
        const QVector<double> s = scores(c);
        double s20 = -1.0, s15 = -1.0;
        for (int i = 0; i < w.size() && i < s.size(); ++i) {
            if (qAbs(w[i] - 20.0) <= 1.5) s20 = s[i];
            if (qAbs(w[i] - 15.0) <= 1.5) s15 = s[i];
        }
        qInfo("caliper-score spacing: w20=%.4f w15=%.4f", s20, s15);
        QVERIFY2(s20 > s15,
                 qPrintable(QStringLiteral("期望宽度 20 的边对应得分更高：%1 vs %2")
                                .arg(s20).arg(s15)));
        QVERIFY2(hasWidthNear(w, 20.0) && hasWidthNear(w, 15.0),
                 "边缘对宽度只作计分缩放因子，不应把宽度 15 的边对删掉");
    }

    // ③ 官方「最大结果数」：启用计分时按分数由高到低保留 N 个
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("expectedPairWidth"), 20.0);
        c.setParam(QStringLiteral("scoreSpacingDiff"), true);
        c.setParam(QStringLiteral("maxCount"), 1);
        c.run(false);
        const QVector<double> w = widths(c);
        qInfo("caliper-score maxCount: kept=%d firstWidth=%.1f",
              w.size(), w.isEmpty() ? -1.0 : w.first());
        QCOMPARE(w.size(), 1);
        QVERIFY2(qAbs(w.first() - 20.0) <= 1.5,
                 "maxCount=1 应留下分数最高（宽度=期望宽度）的边对");
    }

    // ④ 间距曲线改「递减」：比值越小分越高 → maxCount=1 留下宽度 15 的边对。
    //    间距输入 = 距离/边缘对宽度（理想 1）；递减曲线 X0=0/X1=1/XC=1 时
    //    ratio=1.0 得 0 分、ratio=0.75 得 25 分。
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("expectedPairWidth"), 20.0);
        c.setParam(QStringLiteral("scoreSpacing"), true);
        c.setParam(QStringLiteral("spacingCurve"), 1);
        c.setParam(QStringLiteral("spacingX1"), 1.0);
        c.setParam(QStringLiteral("spacingXC"), 1.0);
        c.setParam(QStringLiteral("maxCount"), 1);
        c.run(false);
        const QVector<double> w = widths(c);
        qInfo("caliper-score inverted: kept=%d firstWidth=%.1f",
              w.size(), w.isEmpty() ? -1.0 : w.first());
        QCOMPARE(w.size(), 1);
        QVERIFY2(qAbs(w.first() - 15.0) <= 1.5,
                 "曲线递增时偏差大的边对应得分更高");
    }
}

// VM 卡尺「位置评分」四类 + 官方「模块结果」逐结果字段。
// 官方：投影区域中心点 = 我们矩形 ROI（卡尺线 × ±halfWidth）的中心，即卡尺线中点；
// 候选沿法线的位移 offset 就是「相对投影区域中心的位置差」。
void NodeCoreTest::testCaliperPositionScoringAndResults()
{
    auto makeImg = []() {
        cv::Mat m(200, 300, CV_8UC1, cv::Scalar(50));
        cv::rectangle(m, cv::Rect(145, 0, 20, 200), cv::Scalar(200), cv::FILLED);  // 中心 155（近）
        cv::rectangle(m, cv::Rect(95, 0, 20, 200), cv::Scalar(200), cv::FILLED);   // 中心 105（远）
        return m;
    };
    // 竖直卡尺 col=150，法线向左 → offset = 150 − 中心col；近带 ≈ −5、远带 ≈ +45
    auto setup = [&makeImg](OpencvCaliperNode &c) {
        c.init();
        c.setParam(QStringLiteral("row1"), 50.0);
        c.setParam(QStringLiteral("col1"), 150.0);
        c.setParam(QStringLiteral("row2"), 150.0);
        c.setParam(QStringLiteral("col2"), 150.0);
        c.setParam(QStringLiteral("halfWidth"), 100);
        c.setParam(QStringLiteral("step"), 20.0);
        c.setParam(QStringLiteral("threshold"), 40.0);
        c.setParam(QStringLiteral("edgeMode"), 1);
        c.setParam(QStringLiteral("maxCount"), 1);
        // 只验证位置类计分：关掉默认「间距差」与对比度，避免评分相乘后全部归零
        c.setParam(QStringLiteral("scoreSpacingDiff"), false);
        c.setParam(QStringLiteral("scoreContrast"), false);
        c.setParam(QStringLiteral("scorePairContrast"), false);
        c.setInputImage(OpencvUtil::matToImage(makeImg()));
    };
    auto firstPosition = [](OpencvCaliperNode &c) -> double {
        const QStringList parts = c.getParam(QStringLiteral("edgePositions")).toString()
                                      .split(QLatin1Char(','), Qt::SkipEmptyParts);
        return parts.isEmpty() ? 9999.0 : parts.first().toDouble();
    };

    // ① 位置（绝对）：靠近中心的边对得分更高
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("scorePosition"), true);
        c.run(false);
        const double pos = firstPosition(c);
        qInfo("caliper-position absolute: first=%.2f", pos);
        QVERIFY2(qAbs(pos) < 15.0,
                 qPrintable(QStringLiteral("位置计分应留下靠近中心的边对（offset≈−5），实际 %1").arg(pos)));
    }

    // ② 归一位置：官方分母 = 边缘对宽度
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("expectedPairWidth"), 20.0);
        c.setParam(QStringLiteral("scoreNormPosition"), true);
        c.run(false);
        const double pos = firstPosition(c);
        qInfo("caliper-position normalized: first=%.2f", pos);
        QVERIFY2(qAbs(pos) < 15.0,
                 qPrintable(QStringLiteral("归一位置计分应留下靠近中心的边对，实际 %1").arg(pos)));
    }

    // ③ 相对位置（带符号）：负侧落在曲线 x0 左侧 ⇒ 满分，正侧按偏差降分
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("scoreRelativePosition"), true);
        c.run(false);
        const double pos = firstPosition(c);
        qInfo("caliper-position relative: first=%.2f", pos);
        QVERIFY2(pos < 0.0,
                 qPrintable(QStringLiteral("相对位置计分应优先负侧（靠近中心的边对），实际 %1").arg(pos)));
    }

    // ④ 灰度计分：官方「按边缘灰度或边缘对灰度均值计分」，能正常产出分数即可
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("scoreGray"), true);
        c.run(false);
        const double s = c.getParam(QStringLiteral("avgScore")).toDouble();
        qInfo("caliper-gray: avgScore=%.4f", s);
        QVERIFY(s >= 0.0 && s <= 1.0);
    }

    // ⑤ 官方「模块结果」字段：耗时 / 边缘*极性 / 边缘*位置 / 分数 都齐且与结果数一致
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("maxCount"), 1000);
        c.run(false);
        const int n = c.getParam(QStringLiteral("edgeCount")).toInt();
        const QStringList pol = c.getParam(QStringLiteral("edgePolarities")).toString()
                                    .split(QLatin1Char(','), Qt::SkipEmptyParts);
        const QStringList pos = c.getParam(QStringLiteral("edgePositions")).toString()
                                    .split(QLatin1Char(','), Qt::SkipEmptyParts);
        const QStringList gray = c.getParam(QStringLiteral("edgeGrays")).toString()
                                     .split(QLatin1Char(','), Qt::SkipEmptyParts);
        const QStringList score = c.getParam(QStringLiteral("edgeScores")).toString()
                                      .split(QLatin1Char(','), Qt::SkipEmptyParts);
        const double ms = c.getParam(QStringLiteral("elapsedMs")).toDouble();
        qInfo("caliper-results: n=%d pol=%d pos=%d gray=%d score=%d elapsed=%.2fms",
              n, pol.size(), pos.size(), gray.size(), score.size(), ms);
        QVERIFY(n > 0);
        QCOMPARE(pol.size(), n);
        QCOMPARE(pos.size(), n);
        QCOMPARE(gray.size(), n);
        QCOMPARE(score.size(), n);
        for (const QString &v : pol) {
            const int p = v.toInt();
            QVERIFY2(p == 1 || p == 2,
                     qPrintable(QStringLiteral("极性应按官方 1=黑到白 / 2=白到黑，实际 %1").arg(p)));
        }
        for (const QString &v : gray) {
            const double g = v.toDouble();
            QVERIFY(g >= 0.0 && g <= 255.0);
        }
        QVERIFY(ms >= 0.0);
    }
}

// VM「投影方向」：官方「纵向投影…投向矩形宽 / 横向投影…投向矩形高」。
// 卡尺线竖直 (col=100, row 50..150) 时：横向投影的一维信号沿法线（x），
// 纵向投影的一维信号沿卡尺线（y）。两种方向应分别只能检出与之垂直的边缘。
void NodeCoreTest::testCaliperProjectionDirection()
{
    auto horizontalEdge = []() {          // 水平边缘 y=100（沿 x 方向灰度恒定）
        cv::Mat m(200, 200, CV_8UC1, cv::Scalar(50));
        cv::rectangle(m, cv::Rect(0, 100, 200, 100), cv::Scalar(200), cv::FILLED);
        return m;
    };
    auto verticalEdge = []() {            // 竖直边缘 x=100（沿 y 方向灰度恒定）
        cv::Mat m(200, 200, CV_8UC1, cv::Scalar(50));
        cv::rectangle(m, cv::Rect(100, 0, 100, 200), cv::Scalar(200), cv::FILLED);
        return m;
    };
    auto setup = [](OpencvCaliperNode &c, const cv::Mat &img, int dir) {
        c.init();
        c.setParam(QStringLiteral("row1"), 50.0);
        c.setParam(QStringLiteral("col1"), 100.0);
        c.setParam(QStringLiteral("row2"), 150.0);
        c.setParam(QStringLiteral("col2"), 100.0);
        c.setParam(QStringLiteral("halfWidth"), 30);
        c.setParam(QStringLiteral("step"), 5.0);
        c.setParam(QStringLiteral("threshold"), 40.0);
        c.setParam(QStringLiteral("edgeMode"), 0);
        c.setParam(QStringLiteral("maxCount"), 1000);
        c.setParam(QStringLiteral("scoreContrast"), false);   // 本用例只看几何，不计分
        c.setParam(QStringLiteral("projectionDirection"), dir);
        c.setInputImage(OpencvUtil::matToImage(img));
    };
    auto firstRow = [](OpencvCaliperNode &c) -> double {
        auto obj = c.getOutputData(1);
        if (!obj)
            return -1.0;
        const MeasureResult r = obj->getMeasureResult();
        return r.extraValues.size() >= 2 ? r.extraValues[1] : -1.0;
    };

    // ① 水平边缘：横向投影（信号沿 x）检不出；纵向投影（信号沿 y）检出 y≈100
    {
        OpencvCaliperNode h;
        setup(h, horizontalEdge(), 0);
        h.run(false);
        const int nH = h.getParam(QStringLiteral("edgeCount")).toInt();
        qInfo("caliper-proj horizontalEdge/transverse: edgeCount=%d", nH);
        QCOMPARE(nH, 0);

        OpencvCaliperNode v;
        setup(v, horizontalEdge(), 1);
        v.run(false);
        const int nV = v.getParam(QStringLiteral("edgeCount")).toInt();
        const double row = firstRow(v);
        qInfo("caliper-proj horizontalEdge/longitudinal: edgeCount=%d firstRow=%.1f", nV, row);
        QVERIFY2(nV > 0, "纵向投影应检出水平边缘");
        // 阶跃落在 y=95 与 y=100 两个采样点之间，梯度中心即 97.5；离散估计精度
        // 受 step 限制，放宽到 step/2 + 余量。修复前是 95（偏一整个采样间隔）。
        QVERIFY2(qAbs(row - 100.0) <= 3.0,
                 qPrintable(QStringLiteral("检出的边缘行应在 100 附近，实际 %1").arg(row)));

        // 细采样反证：step 从 5 降到 1，估计应更贴近真实阶跃位置
        OpencvCaliperNode fine;
        setup(fine, horizontalEdge(), 1);
        fine.setParam(QStringLiteral("step"), 1.0);
        fine.run(false);
        const double fineRow = firstRow(fine);
        qInfo("caliper-proj longitudinal step=1: firstRow=%.2f", fineRow);
        QVERIFY2(qAbs(fineRow - 100.0) < qAbs(row - 100.0),
                 qPrintable(QStringLiteral("细采样应更接近 100：step5=%1 / step1=%2")
                                .arg(row).arg(fineRow)));
    }

    // ② 竖直边缘（互为反证）：横向投影检出，纵向投影检不出
    {
        OpencvCaliperNode h;
        setup(h, verticalEdge(), 0);
        h.run(false);
        const int nH = h.getParam(QStringLiteral("edgeCount")).toInt();
        qInfo("caliper-proj verticalEdge/transverse: edgeCount=%d", nH);
        QVERIFY2(nH > 0, "横向投影应检出竖直边缘");

        OpencvCaliperNode v;
        setup(v, verticalEdge(), 1);
        v.run(false);
        const int nV = v.getParam(QStringLiteral("edgeCount")).toInt();
        qInfo("caliper-proj verticalEdge/longitudinal: edgeCount=%d", nV);
        QCOMPARE(nV, 0);
    }
}

// VM 卡尺参数条件显隐：官方「边缘模式设置为边缘对时，才有该参数」、
// 「单边缘时该参数为对比度，边缘对时为边缘对对比度」。
void NodeCoreTest::testCaliperParamVisibility()
{
    OpencvCaliperNode node;
    node.init();
    QScopedPointer<QWidget> panel(node.createParamPanel());
    QVERIFY(panel);

    auto rowIsHidden = [&panel](const QString &name) -> bool {
        for (QFormLayout *f : panel->findChildren<QFormLayout *>()) {
            for (int r = 0; r < f->rowCount(); ++r) {
                QLayoutItem *it = f->itemAt(r, QFormLayout::FieldRole);
                QWidget *w = it ? it->widget() : nullptr;
                if (w && w->objectName() == name)
                    return w->isHidden();
            }
        }
        return true;
    };
    auto labelText = [&panel](const QString &name) -> QString {
        for (QFormLayout *f : panel->findChildren<QFormLayout *>()) {
            for (int r = 0; r < f->rowCount(); ++r) {
                QLayoutItem *field = f->itemAt(r, QFormLayout::FieldRole);
                QWidget *w = field ? field->widget() : nullptr;
                if (!w || w->objectName() != name)
                    continue;
                QLayoutItem *li = f->itemAt(r, QFormLayout::LabelRole);
                if (auto *lb = qobject_cast<QLabel *>(li ? li->widget() : nullptr))
                    return lb->text();
            }
        }
        return QString();
    };

    QComboBox *mode = panel->findChild<QComboBox *>(QStringLiteral("edgeMode"));
    QCheckBox *contrast = panel->findChild<QCheckBox *>(QStringLiteral("scoreContrast"));
    QVERIFY(mode);
    QVERIFY(contrast);
    QVERIFY(panel->findChild<QWidget *>(QStringLiteral("edge1Polarity")));
    QVERIFY(panel->findChild<QWidget *>(QStringLiteral("spacingDiffX0")));

    // 官方 XML 默认：EdgeMode=1（边缘对）、ContrastEnable=True（单边缘对比度）、
    // ContrastPairEnable=False、SizeDiffNormEnable=True（间距差）。
    QCOMPARE(mode->currentIndex(), 1);

    // ① 默认边缘对：边对专属参数可见；单边缘对比度隐藏、边缘对对比度可见
    QVERIFY2(!rowIsHidden(QStringLiteral("edge1Polarity")), "边缘对模式应显示边缘1极性");
    QVERIFY2(!rowIsHidden(QStringLiteral("expectedPairWidth")), "边缘对模式应显示边缘对宽度");
    QVERIFY2(!rowIsHidden(QStringLiteral("scoreSpacing")), "边缘对模式应显示间距计分");
    QVERIFY2(rowIsHidden(QStringLiteral("scoreContrast")), "边缘对模式应隐藏单边缘对比度");
    QVERIFY2(!rowIsHidden(QStringLiteral("scorePairContrast")), "边缘对模式应显示边缘对对比度");
    // 默认「间距差」启用 ⇒ 它自己的曲线参数可见
    QVERIFY2(!rowIsHidden(QStringLiteral("spacingDiffX0")), "默认间距差启用，应显示其曲线参数");

    // ② 切到单边缘：边对专属参数隐藏；单边缘对比度出现、边缘对对比度隐藏
    mode->setCurrentIndex(0);
    QVERIFY2(rowIsHidden(QStringLiteral("edge1Polarity")), "单边缘模式不应显示边缘1极性");
    QVERIFY2(rowIsHidden(QStringLiteral("expectedPairWidth")), "单边缘模式不应显示边缘对宽度");
    QVERIFY2(rowIsHidden(QStringLiteral("scoreSpacing")), "单边缘模式不应显示间距计分");
    QVERIFY2(!rowIsHidden(QStringLiteral("scoreContrast")), "单边缘模式应显示对比度");
    QVERIFY2(rowIsHidden(QStringLiteral("scorePairContrast")), "单边缘模式不应显示边缘对对比度");
    QVERIFY2(rowIsHidden(QStringLiteral("spacingDiffX0")),
             "单边缘模式不应显示间距差（pairOnly）的曲线参数");

    // ③ 两个对比度开关的标签与官方 XML 一致（ContrastEnable / ContrastPairEnable）
    QCOMPARE(labelText(QStringLiteral("scoreContrast")), QStringLiteral("对比度"));
    QCOMPARE(labelText(QStringLiteral("scorePairContrast")), QStringLiteral("边缘对对比度"));

    // ④ 单边缘下把适用的计分项全关 → 曲线参数隐藏；启用「位置」→ 重新出现
    QCheckBox *position = panel->findChild<QCheckBox *>(QStringLiteral("scorePosition"));
    QVERIFY(position);
    contrast->setChecked(false);
    QVERIFY2(rowIsHidden(QStringLiteral("contrastX0")), "对比度关闭后不应显示它的曲线参数");
    position->setChecked(true);
    QVERIFY2(!rowIsHidden(QStringLiteral("positionX0")), "启用位置计分后应显示它的曲线参数");
    QVERIFY(!rowIsHidden(QStringLiteral("positionCurve")));

    // ⑤ updateParamPanel 之后显隐仍保持（面板恢复路径）
    node.updateParamPanel(panel.data());
    QVERIFY2(rowIsHidden(QStringLiteral("edge1Polarity")),
             "面板恢复后不应把已隐藏的边对参数重新露出来");
}

// VM「模糊边缘」：官方「开启后，可增强候选边缘点集的提取能力，获取更多候选点集数，
// 从而可在"干扰点较多的图像"或"边缘模糊的图像"场景中更大可能地提取到目标边缘点」。
void NodeCoreTest::testCaliperBlurEdge()
{
    // 弱边缘：背景 100 → 亮带 130，对比度 30；阈值设 50 时默认检不出
    cv::Mat img(200, 200, CV_8UC1, cv::Scalar(100));
    cv::rectangle(img, cv::Rect(90, 0, 20, 200), cv::Scalar(130), cv::FILLED);

    auto edgeCountWith = [&img](bool blur) -> int {
        OpencvCaliperNode c;
        c.init();
        c.setParam(QStringLiteral("row1"), 50.0);
        c.setParam(QStringLiteral("col1"), 100.0);
        c.setParam(QStringLiteral("row2"), 150.0);
        c.setParam(QStringLiteral("col2"), 100.0);
        c.setParam(QStringLiteral("halfWidth"), 30);
        c.setParam(QStringLiteral("step"), 10.0);
        c.setParam(QStringLiteral("threshold"), 50.0);
        c.setParam(QStringLiteral("edgeMode"), 0);
        c.setParam(QStringLiteral("maxCount"), 1000);
        c.setParam(QStringLiteral("scoreContrast"), false);   // 只看候选数量
        c.setParam(QStringLiteral("blurEdge"), blur);
        c.setInputImage(OpencvUtil::matToImage(img));
        c.run(false);
        return c.getParam(QStringLiteral("edgeCount")).toInt();
    };

    const int nOff = edgeCountWith(false);
    const int nOn = edgeCountWith(true);
    qInfo("caliper-blur-edge: off=%d on=%d", nOff, nOn);
    QVERIFY2(nOff == 0, "对比度 30 < 阈值 50，关闭模糊边缘时不应检出");
    QVERIFY2(nOn > 0, "开启模糊边缘后应纳入更弱的候选");
}

// VM「边缘对」配对：官方未给算法，工程口径是「同剖面内异极性、全部候选对，
// 按分数降序贪心、非重叠」。旧实现强制「原始序列相邻两条边」，一条夹在中间的噪声边
// 就能把真实边对拆散。本用例专门钉住这一点。
void NodeCoreTest::testCaliperPairSelection()
{
    // 亮带 x=90..110，内部再压一条暗线 x=100..102：
    // 剖面边缘序列 = 上升(90) / 下降(100) / 上升(102) / 下降(110)。
    // 真实边对是 (90,110) 宽 20；旧「相邻配对」只会得到 (90,100)=10 与 (102,110)=8。
    cv::Mat img(200, 300, CV_8UC1, cv::Scalar(50));
    cv::rectangle(img, cv::Rect(90, 0, 20, 200), cv::Scalar(200), cv::FILLED);
    cv::rectangle(img, cv::Rect(100, 0, 2, 200), cv::Scalar(80), cv::FILLED);

    OpencvCaliperNode c;
    c.init();
    c.setParam(QStringLiteral("row1"), 50.0);
    c.setParam(QStringLiteral("col1"), 150.0);
    c.setParam(QStringLiteral("row2"), 150.0);
    c.setParam(QStringLiteral("col2"), 150.0);
    c.setParam(QStringLiteral("halfWidth"), 100);
    c.setParam(QStringLiteral("step"), 20.0);
    c.setParam(QStringLiteral("threshold"), 40.0);
    c.setParam(QStringLiteral("edgeMode"), 1);
    c.setParam(QStringLiteral("maxCount"), 1000);
    // 默认「间距差 + 边缘对宽度 10」会把宽 10/8 的噪声对排到最前，遮住真实宽 20 的边对；
    // 本用例只验证配对策略，关掉计分让候选按对比度选优。
    c.setParam(QStringLiteral("scoreSpacingDiff"), false);
    c.setInputImage(OpencvUtil::matToImage(img));
    c.run(false);

    QVector<double> widths;
    if (auto obj = c.getOutputData(3)) {
        const MeasureResult r = obj->getMeasureResult();
        for (int i = 4; i < r.extraValues.size(); i += 5)
            widths.append(r.extraValues[i]);
    }
    bool hasTruePair = false;
    for (double w : widths)
        hasTruePair = hasTruePair || qAbs(w - 20.0) <= 1.5;
    qInfo("caliper-pair-selection: pairs=%d true20=%d", int(widths.size()), int(hasTruePair));
    QVERIFY2(hasTruePair,
             qPrintable(QStringLiteral("中间噪声边不应拆散真实边对（宽 20）：%1")
                            .arg(widths.size())));
}

// VM「结果判断」：官方 XML 的数量判断 / 宽度判断 / 边缘点0X 判断。
// 不满足时模块判 NG，原因写 judgeNote（*Note 口径，失败轮进结果面板）。
void NodeCoreTest::testCaliperJudgment()
{
    cv::Mat img(200, 200, CV_8UC1, cv::Scalar(50));
    cv::rectangle(img, cv::Rect(90, 0, 20, 200), cv::Scalar(200), cv::FILLED);

    auto setup = [&img](OpencvCaliperNode &c) {
        c.init();
        c.setParam(QStringLiteral("row1"), 50.0);
        c.setParam(QStringLiteral("col1"), 100.0);
        c.setParam(QStringLiteral("row2"), 150.0);
        c.setParam(QStringLiteral("col2"), 100.0);
        c.setParam(QStringLiteral("halfWidth"), 30);
        c.setParam(QStringLiteral("step"), 5.0);
        c.setParam(QStringLiteral("threshold"), 60.0);
        c.setParam(QStringLiteral("edgeMode"), 0);
        c.setParam(QStringLiteral("maxCount"), 1000);
        c.setParam(QStringLiteral("scoreContrast"), false);   // 不做分序，保持采集顺序
        c.setInputImage(OpencvUtil::matToImage(img));
    };

    // ① 数量判断：结果数 50，上限 10 → NG；上限 1000 → OK
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("numLimitEnable"), true);
        c.setParam(QStringLiteral("numLimitLow"), 1);
        c.setParam(QStringLiteral("numLimitHigh"), 10);
        c.run(false);
        QVERIFY2(!c.getParam(QStringLiteral("moduleStatus")).toBool(), "数量超上限应判 NG");
        QVERIFY2(c.getParam(QStringLiteral("judgeNote")).toString()
                     .contains(QStringLiteral("数量判断失败")),
                 qPrintable(c.getParam(QStringLiteral("judgeNote")).toString()));

        // 同一节点把上限放回范围内：OK 轮必须清掉上一轮 judgeNote（*Note 同属本轮结果）
        c.setParam(QStringLiteral("numLimitHigh"), 1000);
        c.run(false);
        QVERIFY2(c.getParam(QStringLiteral("moduleStatus")).toBool(), "数量回到范围内应判 OK");
        QVERIFY2(c.getParam(QStringLiteral("judgeNote")).toString().isEmpty(),
                 qPrintable(QStringLiteral("判 NG→OK 后 judgeNote 不得残留：")
                            + c.getParam(QStringLiteral("judgeNote")).toString()));

        OpencvCaliperNode ok;
        setup(ok);
        ok.setParam(QStringLiteral("numLimitEnable"), true);
        ok.setParam(QStringLiteral("numLimitLow"), 1);
        ok.setParam(QStringLiteral("numLimitHigh"), 1000);
        ok.run(false);
        QVERIFY2(ok.getParam(QStringLiteral("moduleStatus")).toBool(), "数量在范围内应判 OK");
    }

    // ①b 框架级：判 NG 走 execute 时也保留输出（画布/结果面板能看到红色结果）
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("numLimitEnable"), true);
        c.setParam(QStringLiteral("numLimitLow"), 1);
        c.setParam(QStringLiteral("numLimitHigh"), 10);
        auto imgObj = QSharedPointer<DataObject>::create();
        imgObj->setImage(OpencvUtil::matToImage(img));
        c.setInputData(0, imgObj);
        QVERIFY2(!c.execute(), "判 NG 应返回失败");
        QVERIFY2(c.isResultNg(), "应标记为「判 NG 但结果有效」");
        QVERIFY2(c.getOutputData(1) != nullptr, "判 NG 后边缘点端口不应被清空");
        QVERIFY2(c.getOutputData(1)->getMeasureResult().extraValues.size() > 0,
                 "判 NG 后边缘点结果应仍然存在");

        // VM 口径：判 NG 但结果有效时，画布结果叠加层应为红色（含边对连线/宽度文字）
        ImageDisplayController ctrl(nullptr, nullptr, nullptr);
        const QVector<OverlayShape> overlay = ctrl.collectOverlayFromNode(&c);
        bool foundRed = false;
        for (const OverlayShape &shape : overlay) {
            if (shape.color.red() > 200 && shape.color.green() < 100)
                foundRed = true;
        }
        QVERIFY2(foundRed, "判 NG 后叠加层应改为红色");
    }

    // ② 宽度判断（边对模式）：宽 20 不在 [30,40] → NG；[18,22] → OK
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("edgeMode"), 1);
        c.setParam(QStringLiteral("scoreSpacingDiff"), false);
        c.setParam(QStringLiteral("edgeWidthLimitEnable"), true);
        c.setParam(QStringLiteral("edgeWidthLimitLow"), 30);
        c.setParam(QStringLiteral("edgeWidthLimitHigh"), 40);
        c.run(false);
        QVERIFY2(!c.getParam(QStringLiteral("moduleStatus")).toBool(), "边对宽度越界应判 NG");
        QVERIFY2(c.getParam(QStringLiteral("judgeNote")).toString()
                     .contains(QStringLiteral("宽度判断失败")),
                 qPrintable(c.getParam(QStringLiteral("judgeNote")).toString()));

        OpencvCaliperNode ok;
        setup(ok);
        ok.setParam(QStringLiteral("edgeMode"), 1);
        ok.setParam(QStringLiteral("scoreSpacingDiff"), false);
        ok.setParam(QStringLiteral("edgeWidthLimitEnable"), true);
        ok.setParam(QStringLiteral("edgeWidthLimitLow"), 18);
        ok.setParam(QStringLiteral("edgeWidthLimitHigh"), 22);
        ok.run(false);
        QVERIFY2(ok.getParam(QStringLiteral("moduleStatus")).toBool(), "宽度在范围内应判 OK");
    }

    // ③ 边缘点0X判断：首个边缘点在 x≈109.5，范围 [0,50] → NG；[100,120] → OK
    {
        OpencvCaliperNode c;
        setup(c);
        c.setParam(QStringLiteral("edge0PointXLimitEnable"), true);
        c.setParam(QStringLiteral("edge0PointXLimitLow"), 0);
        c.setParam(QStringLiteral("edge0PointXLimitHigh"), 50);
        c.run(false);
        QVERIFY2(!c.getParam(QStringLiteral("moduleStatus")).toBool(), "边缘点X越界应判 NG");
        QVERIFY2(c.getParam(QStringLiteral("judgeNote")).toString()
                     .contains(QStringLiteral("边缘点0X判断失败")),
                 qPrintable(c.getParam(QStringLiteral("judgeNote")).toString()));

        OpencvCaliperNode ok;
        setup(ok);
        ok.setParam(QStringLiteral("edge0PointXLimitEnable"), true);
        ok.setParam(QStringLiteral("edge0PointXLimitLow"), 100);
        ok.setParam(QStringLiteral("edge0PointXLimitHigh"), 120);
        ok.run(false);
        QVERIFY2(ok.getParam(QStringLiteral("moduleStatus")).toBool(), "边缘点X在范围内应判 OK");
    }
}

// P0 状态位契约：轮首统一复位。
// ① 禁用节点走 NodeBase::execute() 的早退分支，根本不调 process() —— 只有
//    execute() 开头的复位能清掉上一轮 NG；
// ② 数据型节点走 processDataOutputs()，也要复位；
// ③ 状态位改为 std::atomic 后读写仍正常。
void NodeCoreTest::testResultNgRoundStartReset()
{
    OpencvPixelStatsNode stats;
    stats.init();
    stats.setEnabled(false);
    stats.setResultNg(true);
    QVERIFY(stats.isResultNg());
    QVERIFY2(stats.execute(), "禁用节点应视为通过");
    QVERIFY2(!stats.isResultNg(),
             "禁用节点不调 process()，必须在 NodeBase::execute() 轮首复位 NG");

    FormulaNode formula;
    formula.init();
    formula.setResultNg(true);
    formula.process();          // 走 processDataOutputs() 孪生路径
    QVERIFY2(!formula.isResultNg(), "processDataOutputs() 路径同样要复位 NG");

    stats.setResultNg(true);
    QVERIFY(stats.isResultNg());
    stats.setResultNg(false);
    QVERIFY(!stats.isResultNg());
}

namespace {
/// WS-19：默认异步存图——等待后台队列写完再核对落盘结果。
bool waitImageSaves(int timeoutMs = 5000)
{
    return ImageSaveQueue::instance()->flush(timeoutMs) == 0;
}

// 自定义 process() 覆写的探针：不经过 HalconNode::process() 的轮首清理。
// 第 1 轮写 lastError 与两条 *Note 并判失败；第 2 轮判成功，只重写其中一条 Note。
class RoundReasonProbeNode : public HalconNode
{
public:
    using HalconNode::HalconNode;
    void init() override { HalconNode::init(); }
    bool process() override
    {
        ++m_rounds;
        if (m_rounds == 1) {
            m_params[QStringLiteral("moduleStatus")] = false;
            m_params[QStringLiteral("lastError")] = QStringLiteral("第一轮失败");
            m_params[QStringLiteral("probeNote")] = QStringLiteral("第一轮说明");
            m_params[QStringLiteral("staleNote")] = QStringLiteral("只写第一轮");
            return false;
        }
        m_params[QStringLiteral("moduleStatus")] = true;
        m_params[QStringLiteral("probeNote")] = QStringLiteral("第二轮说明");
        return true;
    }
    int m_rounds = 0;
};
} // namespace

// 原因字段属于"本轮结果"：自定义 process() 覆写不经过基类清理时，NodeBase::execute()
// 必须在轮首统一作废，否则成功轮会继续发布上一轮的 lastError/*Note。
// 同时钉住反向边界：本轮新写的原因必须保留（清理在轮首，不在轮末）。
void NodeCoreTest::testCustomProcessRoundReasonInvalidation()
{
    RoundReasonProbeNode probe;
    probe.init();
    QVERIFY2(!probe.execute(), "第 1 轮应判失败");
    QCOMPARE(probe.getParam(QStringLiteral("lastError")).toString(),
             QStringLiteral("第一轮失败"));
    QCOMPARE(probe.getParam(QStringLiteral("probeNote")).toString(),
             QStringLiteral("第一轮说明"));

    QVERIFY2(probe.execute(), "第 2 轮应判成功");
    QVERIFY2(probe.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "成功轮不得保留上一轮的 lastError");
    QVERIFY2(probe.getParam(QStringLiteral("staleNote")).toString().isEmpty(),
             "成功轮不得保留上一轮的 *Note 原因");
    QCOMPARE(probe.getParam(QStringLiteral("probeNote")).toString(),
             QStringLiteral("第二轮说明"));
}

// 覆写过 execute() 的节点也必须走 NodeBase::execute() 的统一判断入口。
// ColorConversionNode 曾直接 `return process()`，绕过判断、轮首复位与异常保护。
void NodeCoreTest::testCustomExecuteStillJudged()
{
    ColorConversionNode node;
    node.init();
    // 必须是彩色图：该节点对灰度图会直接报"无需转换"判失败，判断就没机会跑
    cv::Mat img(16, 16, CV_8UC3, cv::Scalar(80, 100, 120));
    auto obj = QSharedPointer<DataObject>::create();
    obj->setImage(OpencvUtil::matToImage(img));
    node.setInputData(0, obj);

    QJsonObject c;
    c.insert(QStringLiteral("param"), QStringLiteral("elapsedMs"));
    c.insert(QStringLiteral("op"), QStringLiteral("<"));
    c.insert(QStringLiteral("value"), QStringLiteral("0"));   // 耗时恒 >= 0 ⇒ 恒不满足
    QJsonArray arr;
    arr.append(c);
    node.setParam(QStringLiteral("resJudgeMode"), 0);
    node.setParam(QStringLiteral("resJudgeConditions"),
                  QJsonDocument(arr).toJson(QJsonDocument::Compact));

    QVERIFY2(!node.execute(), "覆写 execute() 的节点也必须应用统一结果判断");
    QVERIFY2(node.isResultNg(), "应判 NG 但结果有效");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("耗时")),
             qPrintable(QStringLiteral("公共字段 elapsedMs 应可读：%1")
                            .arg(node.getParam(QStringLiteral("lastError")).toString())));
}

// VM「排序方式=方向正向」必须在 maxCount 的分数截断 / 边对贪心配对之后**恢复采集顺序**。
// 采集顺序 = 先剖面、再沿一维信号轴的位置（sigPos）；纵向投影时 offset 在同剖面内恒定，
// 用 offset 当次键会把贪心残留顺序当成方向正向输出。
void NodeCoreTest::testCaliperAcquisitionSortOrder()
{
    auto edgePoints = [](OpencvCaliperNode &c) -> QVector<QPointF> {
        QVector<QPointF> pts;
        auto obj = c.getOutputData(1);
        if (!obj)
            return pts;
        const MeasureResult r = obj->getMeasureResult();
        for (int i = 0; i + 1 < r.extraValues.size(); i += 2)
            pts.append(QPointF(r.extraValues[i], r.extraValues[i + 1]));
        return pts;
    };
    auto pairCenters = [](OpencvCaliperNode &c) -> QVector<QPointF> {
        QVector<QPointF> pts;
        auto obj = c.getOutputData(3);
        if (!obj)
            return pts;
        const MeasureResult r = obj->getMeasureResult();
        for (int i = 0; i + 4 < r.extraValues.size(); i += 5)
            pts.append(QPointF((r.extraValues[i] + r.extraValues[i + 2]) * 0.5,
                               (r.extraValues[i + 1] + r.extraValues[i + 3]) * 0.5));
        return pts;
    };

    // ① 单边：3 个不同灰度的亮块 ⇒ 6 条强度不同的边缘；启用位置评分让分数互不相同
    cv::Mat imgB(60, 200, CV_8UC1, cv::Scalar(30));
    imgB(cv::Rect(40, 0, 20, 60)).setTo(100);
    imgB(cv::Rect(100, 0, 20, 60)).setTo(160);
    imgB(cv::Rect(160, 0, 20, 60)).setTo(220);
    OpencvCaliperNode cB;
    cB.init();
    cB.setParam(QStringLiteral("row1"), 10.0);
    cB.setParam(QStringLiteral("col1"), 110.0);
    cB.setParam(QStringLiteral("row2"), 50.0);
    cB.setParam(QStringLiteral("col2"), 110.0);
    cB.setParam(QStringLiteral("halfWidth"), 100);
    cB.setParam(QStringLiteral("step"), 10.0);
    cB.setParam(QStringLiteral("threshold"), 20.0);
    cB.setParam(QStringLiteral("edgeMode"), 0);
    cB.setParam(QStringLiteral("projectionDirection"), 0);
    cB.setParam(QStringLiteral("scorePosition"), true);
    cB.setParam(QStringLiteral("maxCount"), 12);
    cB.setParam(QStringLiteral("sortType"), 0);
    cB.setInputImage(OpencvUtil::matToImage(imgB));
    cB.run(false);

    const QVector<QPointF> ptsB = edgePoints(cB);
    qInfo("caliper-acquisition single: points=%d", ptsB.size());
    QVERIFY2(ptsB.size() >= 4, "单边模式应有足够多的边缘点用于检验顺序");
    // 亚像素插值必须把位置夹在 [m, m+1]：二次项接近 0 时若不 clamp，
    // sub 可达巨值 → floor(sub) 未定义、灰度外插、坐标溢出/NaN。
    for (const QPointF &p : ptsB) {
        QVERIFY2(std::isfinite(p.x()) && std::isfinite(p.y())
                     && p.x() >= -2.0 && p.x() <= 202.0
                     && p.y() >= -2.0 && p.y() <= 62.0,
                 qPrintable(QStringLiteral("边缘点坐标应有限且不溢出图像：(%1,%2)")
                                .arg(p.x()).arg(p.y())));
    }
    // 剖面沿卡尺线（row 递增）；卡尺线竖直 u=(0,1) ⇒ 法线 n=(-1,0) 朝 −x，
    // 故同剖面内沿信号轴前进对应 col **递减**。采集顺序 = (row 递增, col 递减)。
    for (int i = 1; i < ptsB.size(); ++i) {
        const QPointF &a = ptsB.at(i - 1);
        const QPointF &b = ptsB.at(i);
        QVERIFY2(b.y() + 1e-6 >= a.y()
                     && (qAbs(b.y() - a.y()) > 1e-6 || b.x() - 1e-6 <= a.x()),
                 qPrintable(QStringLiteral("方向正向应按采集顺序 (row↑, col↓)，"
                                          "第 %1 点 (%2,%3) → 第 %4 点 (%5,%6)")
                                .arg(i - 1).arg(a.x()).arg(a.y())
                                .arg(i).arg(b.x()).arg(b.y())));
    }

    // ② 纵向投影 + 边对：贪心配对会打乱生成顺序，组内必须按信号轴位置递增
    cv::Mat imgC(200, 200, CV_8UC1, cv::Scalar(30));
    imgC(cv::Rect(0, 60, 200, 15)).setTo(200);
    imgC(cv::Rect(0, 90, 200, 15)).setTo(200);
    imgC(cv::Rect(0, 120, 200, 15)).setTo(200);
    OpencvCaliperNode cC;
    cC.init();
    cC.setParam(QStringLiteral("row1"), 50.0);
    cC.setParam(QStringLiteral("col1"), 100.0);
    cC.setParam(QStringLiteral("row2"), 150.0);
    cC.setParam(QStringLiteral("col2"), 100.0);
    cC.setParam(QStringLiteral("halfWidth"), 5);
    cC.setParam(QStringLiteral("step"), 5.0);
    cC.setParam(QStringLiteral("threshold"), 20.0);
    cC.setParam(QStringLiteral("edgeMode"), 1);
    cC.setParam(QStringLiteral("projectionDirection"), 1);   // 信号沿卡尺线（y）
    // maxCount 注册下限是 1，setParam(0) 会被夹到 1；用大值表示"不截断"
    cC.setParam(QStringLiteral("maxCount"), 1000);
    cC.setParam(QStringLiteral("sortType"), 0);
    cC.setInputImage(OpencvUtil::matToImage(imgC));
    cC.run(false);

    const QVector<QPointF> pairsC = pairCenters(cC);
    qInfo("caliper-acquisition longitudinal pairs: %d", pairsC.size());
    QVERIFY2(pairsC.size() >= 4, "纵向投影应配出足够多的边对");
    int sameProfileChecked = 0;
    for (int i = 1; i < pairsC.size(); ++i) {
        const QPointF &a = pairsC.at(i - 1);
        const QPointF &b = pairsC.at(i);
        if (qAbs(a.x() - b.x()) > 1e-6)
            continue;   // 跨剖面，row 会回跳
        ++sameProfileChecked;
        QVERIFY2(b.y() + 1e-6 >= a.y(),
                 qPrintable(QStringLiteral("同剖面内边对应按信号轴 y 递增："
                                          "(%1,%2) → (%3,%4)")
                                .arg(a.x()).arg(a.y()).arg(b.x()).arg(b.y())));
    }
    QVERIFY2(sameProfileChecked > 0, "应至少有一个剖面配出多条边对");
}

// 一轮执行结果必须能从**单个原子**读出一致快照：分别读 moduleStatus（参数表）与
// isResultNg() 会在「轮首已复位 NG、参数表还是上一轮值」的窗口里拿到矛盾态。
void NodeCoreTest::testResultStateSnapshot()
{
    OpencvPixelStatsNode node;
    node.init();
    cv::Mat img(10, 10, CV_8UC1, cv::Scalar(0));
    img(cv::Rect(5, 0, 5, 10)).setTo(cv::Scalar(255));
    auto obj = QSharedPointer<DataObject>::create();
    obj->setImage(OpencvUtil::matToImage(img));
    node.setInputData(0, obj);

    NodeBase::ResultState s = node.resultState();
    QVERIFY2(!s.executed, "未执行时 executed 应为 false");

    node.setParam(QStringLiteral("resJudgeConditions"), QString());
    QVERIFY2(node.execute(), "无条件配置应判 OK");
    s = node.resultState();
    QVERIFY(s.executed);
    QVERIFY(s.moduleOk);
    QVERIFY(!s.resultNg);
    QVERIFY(!node.isResultNg());

    QJsonObject cond;
    cond.insert(QStringLiteral("param"), QStringLiteral("maxGray"));
    cond.insert(QStringLiteral("op"), QStringLiteral(">"));
    cond.insert(QStringLiteral("value"), QStringLiteral("9999"));
    QJsonArray arr;
    arr.append(cond);
    node.setParam(QStringLiteral("resJudgeMode"), 0);
    node.setParam(QStringLiteral("resJudgeConditions"),
                  QJsonDocument(arr).toJson(QJsonDocument::Compact));
    QVERIFY2(!node.execute(), "恒不满足条件应判 NG");
    s = node.resultState();
    QVERIFY(s.executed);
    QVERIFY(!s.moduleOk);
    QVERIFY(s.resultNg);
    // 快照与分别读取必须一致（这正是原子快照要保证的）
    QCOMPARE(s.resultNg, node.isResultNg());
    QCOMPARE(s.moduleOk, node.getParam(QStringLiteral("moduleStatus")).toBool());

    node.resetRoundState();   // 模拟被跳过/轮首遍历复位
    s = node.resultState();
    QVERIFY2(!s.executed, "轮首复位后本轮不应再被当作已执行");
    QVERIFY(!s.resultNg);
    QVERIFY(!s.moduleOk);

    // 禁用节点没跑 process()：本轮状态必须干净，不能挂上一轮 NG / 原因 / 耗时
    node.setParam(QStringLiteral("moduleStatus"), false);
    node.setParam(QStringLiteral("lastError"), QStringLiteral("上一轮判红原因"));
    node.setEnabled(false);
    QVERIFY2(node.execute(), "禁用节点应视为通过");
    const NodeBase::ResultState disabled = node.resultState();
    QVERIFY(disabled.executed);
    QVERIFY(disabled.moduleOk);
    QVERIFY(!disabled.resultNg);
    QVERIFY2(node.lastElapsedMs() == 0, "禁用节点本轮耗时应为 0");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "禁用节点不应残留上一轮判红原因");
    node.setEnabled(true);
}

// 稳定性防线：参数脏值不得静默变 0、超大输出尺寸与超长 ROI 不得冻结/OOM。
void NodeCoreTest::testStabilityGuards()
{
    // ① HalconNode::setParam 对转换失败的字符串回退声明默认值
    ResizeNode resize;
    resize.init();
    resize.setParam(QStringLiteral("widthValue"), QStringLiteral("not-a-number"));
    const QVariant w = resize.getParam(QStringLiteral("widthValue"));
    QCOMPARE(w.toInt(), 800);
    QVERIFY2(w.typeId() == QMetaType::Int,
             "失败的字符串不应原样留在 Int 参数里（run() 会静默 toInt()=0）");

    // ② Resize 像素总量封顶：注册上限 65000² 会申请约 12 GB
    cv::Mat img(16, 16, CV_8UC1, cv::Scalar(80));
    resize.setInputImage(OpencvUtil::matToImage(img));
    resize.setParam(QStringLiteral("widthValue"), 65000);
    resize.setParam(QStringLiteral("heightValue"), 65000);
    resize.run(false);
    QVERIFY2(!resize.getParam(QStringLiteral("moduleStatus")).toBool(),
             "65000×65000 应被像素总量封顶拦下");
    QVERIFY2(resize.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("过大")),
             "封顶必须给出可读原因");

    // ③ 卡尺超大 ROI 端点：端点夹到图像内 + K 封顶，不再产生十万级剖面
    OpencvCaliperNode caliper;
    caliper.init();
    caliper.setParam(QStringLiteral("row1"), 0.0);
    caliper.setParam(QStringLiteral("col1"), 0.0);
    caliper.setParam(QStringLiteral("row2"), 100000.0);
    caliper.setParam(QStringLiteral("col2"), 100000.0);
    caliper.setParam(QStringLiteral("step"), 1.0);
    caliper.setParam(QStringLiteral("halfWidth"), 10);
    caliper.setInputImage(OpencvUtil::matToImage(img));
    QElapsedTimer timer;
    timer.start();
    caliper.run(false);
    qInfo("caliper-stability: huge ROI elapsed=%lld ms", timer.elapsed());
    QVERIFY2(timer.elapsed() < 5000,
             qPrintable(QStringLiteral("超大 ROI 不应冻结执行线程（实际 %1 ms）")
                            .arg(timer.elapsed())));
}

// 运行时参数归一化：用 setParamDirect 绕过 setParam 的范围钳制（模拟方案被手工
// 编辑 / fromJson 直写 / 参数引用注入坏值），execute() 之后必须被夹回注册范围。
template <class T>
class ParamInjectProbe : public T
{
public:
    void inject(const QString &key, const QVariant &value)
    {
        this->setParamDirect(key, value);
    }
};

void NodeCoreTest::testRuntimeParamNormalization()
{
    cv::Mat img(16, 16, CV_8UC1, cv::Scalar(80));
    const ImageFrame himage = OpencvUtil::matToImage(img);

    auto feed = [&himage](auto &probe) {
        probe.init();
        probe.setInputImage(himage);
    };

    // B3 形态学：iterations 注册 0..10，注入 20 亿
    {
        ParamInjectProbe<OpencvMorphNode> p;
        feed(p);
        p.inject(QStringLiteral("iterations"), 2000000000);
        p.execute();
        QCOMPARE(p.getParam(QStringLiteral("iterations")).toInt(), 10);
    }
    // B4 二值化：gaussSigma 注册 0.1..100，注入 1e300
    {
        ParamInjectProbe<OpencvThresholdNode> p;
        feed(p);
        p.inject(QStringLiteral("gaussSigma"), 1e300);
        p.execute();
        QCOMPARE(p.getParam(QStringLiteral("gaussSigma")).toDouble(), 100.0);
    }
    // B6 DNN 分割：inputWidth 注册 32..4096，注入 100000（否则 letter 分配 30 GB）
    {
        ParamInjectProbe<DnnSegmentNode> p;
        feed(p);
        p.inject(QStringLiteral("inputWidth"), 100000);
        p.execute();
        QCOMPARE(p.getParam(QStringLiteral("inputWidth")).toInt(), 4096);
    }
    // B9 拟合直线：maxContours 注册 1..1000，注入负值
    {
        ParamInjectProbe<OpencvFitLineNode> p;
        feed(p);
        p.inject(QStringLiteral("maxContours"), -1);
        p.execute();
        QCOMPARE(p.getParam(QStringLiteral("maxContours")).toInt(), 1);
    }
    // 脏字符串：必须回退声明默认值，且类型修正为 Double
    {
        ParamInjectProbe<OpencvCaliperNode> p;
        feed(p);
        p.inject(QStringLiteral("threshold"), QStringLiteral("dirty"));
        p.execute();
        const QVariant v = p.getParam(QStringLiteral("threshold"));
        QVERIFY2(v.typeId() == QMetaType::Double, "脏字符串不得留在 Double 参数里");
        QCOMPARE(v.toDouble(), 15.0);
    }
}

// NodeBase 的 4 个执行状态位改为 std::atomic 后：读写仍正确，且 toJson / 三元
// 表达式里的显式 .load() 不丢值（QJsonValue 不接受 atomic 的拷贝赋值）。
void NodeCoreTest::testAtomicNodeFlagsSerialization()
{
    OpencvPixelStatsNode node;
    node.init();
    node.setEnabled(false);
    QVERIFY(!node.isEnabled());
    node.setEnabled(true);
    QVERIFY(node.isEnabled());

    const QJsonObject json = node.toJson();
    QVERIFY2(json.contains(QStringLiteral("enabled")), "toJson 应写出 enabled");
    QVERIFY2(json.value(QStringLiteral("enabled")).toBool(), "enabled 应为 true");
    QVERIFY2(json.contains(QStringLiteral("executionSuccess")),
             "toJson 应写出 executionSuccess（atomic 需显式 load）");

    cv::Mat img(10, 10, CV_8UC1, cv::Scalar(80));
    auto obj = QSharedPointer<DataObject>::create();
    obj->setImage(OpencvUtil::matToImage(img));
    node.setInputData(0, obj);
    QVERIFY2(node.execute(), "原子化后节点仍应能正常执行");
    QVERIFY2(node.resultState().executed, "执行后应提交状态快照");
}

// 通道分割/合并（VM「图像分割」类对标）：split → merge 往返字节级相等 + 边界判失败
void NodeCoreTest::testFitRoiBoundary_data()
{
    QTest::addColumn<bool>("circle");
    QTest::addColumn<QRect>("roi");
    QTest::addColumn<bool>("expectedOk");
    for (bool circle : {false, true}) {
        const QByteArray prefix = circle ? "circle-" : "line-";
        QTest::newRow((prefix + "full-image").constData()) << circle << QRect(0, 0, 0, 0) << true;
        QTest::newRow((prefix + "zero-width").constData()) << circle << QRect(400, 400, 0, 50) << true;
        QTest::newRow((prefix + "zero-height").constData()) << circle << QRect(400, 400, 50, 0) << true;
        QTest::newRow((prefix + "inside").constData()) << circle << QRect(130, 100, 90, 100) << true;
        QTest::newRow((prefix + "clip-right").constData()) << circle << QRect(130, 100, 300, 100) << true;
        QTest::newRow((prefix + "clip-bottom").constData()) << circle << QRect(130, 100, 90, 300) << true;
        QTest::newRow((prefix + "clip-both").constData()) << circle << QRect(130, 100, 300, 300) << true;
        QTest::newRow((prefix + "outside-right").constData()) << circle << QRect(400, 100, 50, 50) << false;
        QTest::newRow((prefix + "outside-bottom").constData()) << circle << QRect(130, 400, 50, 50) << false;
        QTest::newRow((prefix + "touch-right").constData()) << circle << QRect(320, 100, 50, 50) << false;
        QTest::newRow((prefix + "touch-bottom").constData()) << circle << QRect(130, 240, 50, 50) << false;
    }
}

void NodeCoreTest::testFitRoiBoundary()
{
    QFETCH(bool, circle);
    QFETCH(QRect, roi);
    QFETCH(bool, expectedOk);
    QScopedPointer<HalconNode> node(circle ? static_cast<HalconNode *>(new OpencvFitCircleNode)
                                          : static_cast<HalconNode *>(new OpencvFitLineNode));
    node->init();
    cv::Mat image(240, 320, CV_8UC1, cv::Scalar(0));
    if (circle)
        cv::circle(image, cv::Point(170, 140), 20, cv::Scalar(255), 1);
    else
        cv::line(image, cv::Point(150, 120), cv::Point(190, 160), cv::Scalar(255), 1);
    if (expectedOk && roi.width() > 0 && roi.height() > 0)
        cv::circle(image, cv::Point(55, 50), 40, cv::Scalar(255), 1);
    auto input = QSharedPointer<DataObject>::create();
    input->setImage(OpencvUtil::matToImage(image));
    node->setInputData(0, input);
    node->setParam(QStringLiteral("roiCol"), 130);
    node->setParam(QStringLiteral("roiRow"), 100);
    node->setParam(QStringLiteral("roiWidth"), 90);
    node->setParam(QStringLiteral("roiHeight"), 100);
    QVERIFY(node->execute());
    QVERIFY(node->getOutputData(0));
    QVERIFY(node->getOutputData(0)->hasMeasureResult());
    QVERIFY(qAbs(node->getParam(QStringLiteral("fitCol")).toDouble() - 170.0) < 1.0);
    QVERIFY(qAbs(node->getParam(QStringLiteral("fitRow")).toDouble() - 140.0) < 1.0);

    node->setParam(QStringLiteral("roiCol"), roi.x());
    node->setParam(QStringLiteral("roiRow"), roi.y());
    node->setParam(QStringLiteral("roiWidth"), roi.width());
    node->setParam(QStringLiteral("roiHeight"), roi.height());
    QCOMPARE(node->execute(), expectedOk);
    QCOMPARE(node->getParam(QStringLiteral("moduleStatus")).toBool(), expectedOk);
    if (expectedOk) {
        const auto output = node->getOutputData(0);
        QVERIFY(output && output->hasMeasureResult());
        const QVector<MeasureResult> results = output->measureResults();
        QCOMPARE(results.size(), 1);
        QVERIFY(results.first().valid);
        QVERIFY(qAbs(node->getParam(QStringLiteral("fitCol")).toDouble() - 170.0) < 1.0);
        QVERIFY(qAbs(node->getParam(QStringLiteral("fitRow")).toDouble() - 140.0) < 1.0);
        QVERIFY(qAbs(results.first().value - (circle ? 20.0 : 45.0)) < 1.0);
        const QPointF center = circle ? results.first().point1
                                     : (results.first().point1 + results.first().point2) * 0.5;
        QVERIFY(qAbs(center.x() - 170.0) < 1.0);
        QVERIFY(qAbs(center.y() - 140.0) < 1.0);
        QVERIFY(node->getParam(QStringLiteral("fitPointCount")).toInt() > 0);
        QVERIFY(node->getParam(QStringLiteral("lastError")).toString().isEmpty());
    } else {
        QVERIFY(!node->getOutputData(0));
        QVERIFY(!node->getOutputData(1));
        QVERIFY(node->getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("ROI")));
        QCOMPARE(node->getParam(QStringLiteral("fitCol")).toDouble(), 0.0);
        QCOMPARE(node->getParam(QStringLiteral("fitRow")).toDouble(), 0.0);
        QCOMPARE(node->getParam(QStringLiteral("fitPointCount")).toInt(), 0);
        QCOMPARE(node->getParam(circle ? QStringLiteral("fitRadius") : QStringLiteral("fitAngle")).toDouble(), 0.0);
        node->applyGeometryRoi(RoiShape());
        QVERIFY(node->execute());
        QVERIFY(node->getOutputData(0)->hasMeasureResult());
        QVERIFY(node->getParam(QStringLiteral("lastError")).toString().isEmpty());
    }
}

void NodeCoreTest::testFitFailureClearsResults_data()
{
    QTest::addColumn<bool>("circle");
    QTest::addColumn<int>("failure");
    for (bool circle : {false, true}) {
        const QByteArray prefix = circle ? "circle-" : "line-";
        QTest::newRow((prefix + "missing-image").constData()) << circle << 0;
        QTest::newRow((prefix + "no-contour").constData()) << circle << 1;
        QTest::newRow((prefix + "too-few-points").constData()) << circle << 2;
        QTest::newRow((prefix + "unsupported-image-type").constData()) << circle << 3;
    }
}

void NodeCoreTest::testFitFailureClearsResults()
{
    QFETCH(bool, circle);
    QFETCH(int, failure);
    QScopedPointer<HalconNode> node(circle ? static_cast<HalconNode *>(new OpencvFitCircleNode)
                                          : static_cast<HalconNode *>(new OpencvFitLineNode));
    node->init();
    cv::Mat image(240, 320, CV_8UC1, cv::Scalar(0));
    if (circle)
        cv::circle(image, cv::Point(170, 140), 20, cv::Scalar(255), 1);
    else
        cv::line(image, cv::Point(150, 120), cv::Point(190, 160), cv::Scalar(255), 1);
    auto input = QSharedPointer<DataObject>::create();
    input->setImage(OpencvUtil::matToImage(image));
    node->setInputData(0, input);
    QVERIFY(node->execute());
    QVERIFY(node->getOutputData(0)->hasMeasureResult());
    QVERIFY(node->getParam(QStringLiteral("fitCol")).toDouble() > 0.0);
    QVERIFY(node->getParam(QStringLiteral("fitRow")).toDouble() > 0.0);
    QVERIFY(node->getParam(QStringLiteral("fitPointCount")).toInt() > 0);
    const QString shapeKey = circle ? QStringLiteral("fitRadius") : QStringLiteral("fitAngle");
    QVERIFY(node->getParam(shapeKey).toDouble() > 0.0);

    if (failure == 0) {
        node->setInputData(0, {});
    } else if (failure == 2) {
        node->setParam(QStringLiteral("minPoints"), 100000);
    } else {
        cv::Mat badImage(240, 320, failure == 3 ? CV_16UC1 : CV_8UC1, cv::Scalar(0));
        auto badInput = QSharedPointer<DataObject>::create();
        badInput->setImage(OpencvUtil::matToImage(badImage));
        node->setInputData(0, badInput);
    }
    QVERIFY(!node->execute());
    QVERIFY(!node->getParam(QStringLiteral("moduleStatus")).toBool());
    QVERIFY(!node->getOutputData(0));
    QVERIFY(!node->getOutputData(1));
    QCOMPARE(node->getParam(QStringLiteral("fitCol")).toDouble(), 0.0);
    QCOMPARE(node->getParam(QStringLiteral("fitRow")).toDouble(), 0.0);
    QCOMPARE(node->getParam(QStringLiteral("fitPointCount")).toInt(), 0);
    QCOMPARE(node->getParam(shapeKey).toDouble(), 0.0);

    node->setInputData(0, input);
    node->setParam(QStringLiteral("minPoints"), circle ? 10 : 20);
    QVERIFY(node->execute());
    QVERIFY(node->getOutputData(0)->hasMeasureResult());
    QVERIFY(node->getParam(QStringLiteral("lastError")).toString().isEmpty());
}

void NodeCoreTest::testChannelSplitAndMergeRoundtrip()
{
    // ① RGB split：3 通道输入产出 3 个单通道，第 4 端口空
    {
        cv::Mat rgb(8, 8, CV_8UC3);
        for (int r = 0; r < 8; ++r) {
            for (int c = 0; c < 8; ++c) {
                // BGR 顺序：B=10, G=20, R=30
                rgb.at<cv::Vec3b>(r, c) = cv::Vec3b(10, 20, 30);
            }
        }

        ChannelSplitNode split;
        split.init();
        auto obj = QSharedPointer<DataObject>::create();
        obj->setImage(OpencvUtil::matToImage(rgb));
        split.setInputData(0, obj);
        QVERIFY2(split.execute(), "RGB split 应成功");
        QCOMPARE(split.logicalOutputPortCount(), 4);

        const auto ch0 = split.getOutputData(0);
        const auto ch1 = split.getOutputData(1);
        const auto ch2 = split.getOutputData(2);
        const auto ch3 = split.getOutputData(3);
        QVERIFY(ch0 && ch0->getImage().IsInitialized());
        QVERIFY(ch1 && ch1->getImage().IsInitialized());
        QVERIFY(ch2 && ch2->getImage().IsInitialized());
        QVERIFY2(!ch3, "RGB 只有 3 通道 ⇒ 端口 3 应为空");

        const cv::Mat m0 = OpencvUtil::imageToMat(ch0->getImage());
        const cv::Mat m1 = OpencvUtil::imageToMat(ch1->getImage());
        const cv::Mat m2 = OpencvUtil::imageToMat(ch2->getImage());
        QCOMPARE(m0.channels(), 1);
        // ChannelSplit 按对外 RGB 语义输出通道；这里只钉集合，避免把显示口径写死进测试。
        // 这里只钉"3 个值组成的集合 = {10, 20, 30}"，具体哪一端口拿哪一值不跨平台稳定。
        QVector<int> got = {
            static_cast<int>(m0.at<uchar>(0, 0)),
            static_cast<int>(m1.at<uchar>(0, 0)),
            static_cast<int>(m2.at<uchar>(0, 0))
        };
        std::sort(got.begin(), got.end());
        const QVector<int> expected = {10, 20, 30};
        QCOMPARE(got, expected);

        // 往返：merge(split(rgb)) 字节级相等
        ChannelMergeNode merge;
        merge.init();
        merge.setInputData(0, ch0);
        merge.setInputData(1, ch1);
        merge.setInputData(2, ch2);
        QVERIFY2(merge.execute(), "3 通道 merge 应成功");

        const auto merged = merge.getOutputData(0);
        QVERIFY(merged && merged->getImage().IsInitialized());
        const cv::Mat round = OpencvUtil::imageToMat(merged->getImage());
        QCOMPARE(round.channels(), 3);
        QCOMPARE(round.rows, rgb.rows);
        QCOMPARE(round.cols, rgb.cols);
        for (int r = 0; r < 8; ++r) {
            for (int c = 0; c < 8; ++c) {
                QCOMPARE(round.at<cv::Vec3b>(r, c), rgb.at<cv::Vec3b>(r, c));
            }
        }
    }

    // ② 2 通道往返（Compose2 路径）
    {
        cv::Mat gray1(4, 4, CV_8UC1, cv::Scalar(77));
        cv::Mat gray2(4, 4, CV_8UC1, cv::Scalar(199));

        ChannelMergeNode merge2;
        merge2.init();
        auto o1 = QSharedPointer<DataObject>::create();
        auto o2 = QSharedPointer<DataObject>::create();
        o1->setImage(OpencvUtil::matToImage(gray1));
        o2->setImage(OpencvUtil::matToImage(gray2));
        merge2.setInputData(0, o1);
        merge2.setInputData(1, o2);
        QVERIFY2(merge2.execute(), "2 通道 merge 应成功");

        const auto merged2 = merge2.getOutputData(0);
        QVERIFY(merged2);
        // 直接通过 cv::Mat 通道校验（2 通道往返，不经过 HALCON）。
        const ImageFrame merged2Img = merged2->getImage();
        QVERIFY(merged2Img.IsInitialized());
        QCOMPARE(merged2Img.mat().channels(), 2);
        std::vector<cv::Mat> merged2Planes;
        cv::split(merged2Img.mat(), merged2Planes);
        QCOMPARE(static_cast<int>(merged2Planes.size()), 2);
        QCOMPARE(static_cast<int>(merged2Planes[0].at<uchar>(0, 0)), 77);
        QCOMPARE(static_cast<int>(merged2Planes[1].at<uchar>(0, 0)), 199);

        // 再 split：应回到两个单通道
        ChannelSplitNode split2;
        split2.init();
        split2.setInputData(0, merged2);
        QVERIFY2(split2.execute(), "2 通道 split 应成功");
        const cv::Mat s0 = OpencvUtil::imageToMat(split2.getOutputData(0)->getImage());
        const cv::Mat s1 = OpencvUtil::imageToMat(split2.getOutputData(1)->getImage());
        QCOMPARE(s0.channels(), 1);
        QCOMPARE(s1.channels(), 1);
        QCOMPARE(static_cast<int>(s0.at<uchar>(0, 0)), 77);
        QCOMPARE(static_cast<int>(s1.at<uchar>(0, 0)), 199);
        QVERIFY(!split2.getOutputData(2));
    }

    // ③ HSV 路径：只验证 colorSpace=1 能正常跑 + 输出 H/S/V 3 个单通道
    {
        cv::Mat rgb(4, 4, CV_8UC3, cv::Scalar(255, 0, 0));   // 纯蓝（BGR）
        ChannelSplitNode splitH;
        splitH.init();
        splitH.setParam(QStringLiteral("colorSpace"), 1);     // HSV
        auto obj = QSharedPointer<DataObject>::create();
        obj->setImage(OpencvUtil::matToImage(rgb));
        splitH.setInputData(0, obj);
        QVERIFY2(splitH.execute(), "HSV split 应成功");
        QVERIFY(splitH.getOutputData(0));
        QVERIFY(splitH.getOutputData(1));
        QVERIFY(splitH.getOutputData(2));
        QVERIFY(!splitH.getOutputData(3));
    }

    // ④ 灰度输入：split 按"实际通道数"产出 1 个单通道（端口 1-3 空）
    {
        ChannelSplitNode splitG;
        splitG.init();
        auto gray = QSharedPointer<DataObject>::create();
        gray->setImage(OpencvUtil::matToImage(cv::Mat(4, 4, CV_8UC1, cv::Scalar(128))));
        splitG.setInputData(0, gray);
        QVERIFY2(splitG.execute(), "灰度 split 应成功（产出 1 通道）");
        QVERIFY(splitG.getOutputData(0));
        QVERIFY2(!splitG.getOutputData(1), "灰度只有 1 通道 ⇒ 端口 1-3 必须空");
        QVERIFY(!splitG.getOutputData(2));
        QVERIFY(!splitG.getOutputData(3));
    }

    // ⑤ 负向：空输入必须判失败
    {
        ChannelSplitNode splitE;
        splitE.init();
        QVERIFY2(!splitE.execute(), "空输入 split 必须判失败");
        QVERIFY2(!splitE.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
                 "split 失败必须有可读原因（现场红节点要有 lastError）");
    }

    // ⑥ 负向：merge 只接一个通道必须判失败（不静默退化）
    {
        ChannelMergeNode merge;
        merge.init();
        auto only1 = QSharedPointer<DataObject>::create();
        only1->setImage(OpencvUtil::matToImage(cv::Mat(4, 4, CV_8UC1, cv::Scalar(100))));
        merge.setInputData(0, only1);
        QVERIFY2(!merge.execute(), "ChannelMerge 只接一个通道必须判失败");
        QVERIFY2(!merge.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
                 "merge 失败必须有可读原因（现场红节点要有 lastError）");
    }

    // ⑥ HSV 只接受恰好 3 通道（2026-11-12 审核）：旧实现 `ch >= 3` 会把 4 通道
    //    也放进转换分支，而 imageToMat 只支持 1/3 通道 ⇒ 返回空 Mat 后 workImage
    //    保持原图，参数说 HSV、实际输出 RGB 且完全不报错。
    {
        ChannelMergeNode merge4;
        merge4.init();
        for (int i = 0; i < 4; ++i) {
            auto ch = QSharedPointer<DataObject>::create();
            ch->setImage(OpencvUtil::matToImage(
                cv::Mat(4, 4, CV_8UC1, cv::Scalar(50 + i * 10))));
            merge4.setInputData(i, ch);
        }
        QVERIFY2(merge4.execute(), "造 4 通道图应成功");
        const auto four = merge4.getOutputData(0);
        QVERIFY(four && four->getImage().IsInitialized());

        ChannelSplitNode split4;
        split4.init();
        split4.setParam(QStringLiteral("colorSpace"), 1);   // HSV
        split4.setInputData(0, four);
        QVERIFY2(!split4.execute(), "4 通道 HSV 必须明确失败，不能静默按 RGB 输出");
        QVERIFY2(!split4.getParam(QStringLiteral("moduleStatus")).toBool(),
                 "失败时 moduleStatus 必须为 false");
    }

    // 回归臂：3 通道 HSV 仍要成功，别把正常路径一起关掉
    {
        cv::Mat rgb(8, 8, CV_8UC3, cv::Scalar(10, 20, 30));
        ChannelSplitNode ok;
        ok.init();
        ok.setParam(QStringLiteral("colorSpace"), 1);
        auto obj = QSharedPointer<DataObject>::create();
        obj->setImage(OpencvUtil::matToImage(rgb));
        ok.setInputData(0, obj);
        QVERIFY2(ok.execute(), "3 通道 HSV 应仍成功");
    }
}

void NodeCoreTest::testOutputImageSavesByRule()
{
    // 独立测试进程不经过 MainWindow/NodeFactory，注册表需自行填充
    registerAllNodes();
    // 注册：图像采集分组 + IMAGE_ACQUISITION 分类
    const auto *reg = NodeRegistry::instance().findById(QStringLiteral("OutputImageNode"));
    QVERIFY2(reg, "输出图像节点未注册");
    QCOMPARE(reg->displayName, QStringLiteral("输出图像"));
    QCOMPARE(int(reg->category), int(NodeBase::IMAGE_ACQUISITION));
    QCOMPARE(reg->group, QStringLiteral("图像采集"));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("snap"));
    node.setParam(QStringLiteral("format"), 0);   // png
    node.setParam(QStringLiteral("overwrite"), false);

    cv::Mat img(8, 6, CV_8UC3, cv::Scalar(12, 34, 56));
    // 基类 process() 会从 m_inputData[0] 同步输入图，必须走端口而不是 setInputImage
    auto imgObj = QSharedPointer<DataObject>::create();
    imgObj->setImage(OpencvUtil::matToImage(img));
    node.setInputData(0, imgObj);
    QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QVERIFY(node.getParam(QStringLiteral("moduleStatus")).toBool());
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    const QString first = node.getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(QFileInfo::exists(first), qPrintable(first));
    QVERIFY2(first.endsWith(QStringLiteral("snap_001.png")), qPrintable(first));
    // 像素往返：必须真的写出图像，而不是只记了个路径
    const cv::Mat back = cv::imread(first.toStdString());
    QVERIFY2(!back.empty(), "写出的 PNG 读不回来");
    QCOMPARE(back.size(), img.size());

    // 第二次运行同名不覆盖：自动加序号
    node.execute();
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    const QString second = node.getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(second.endsWith(QStringLiteral("snap_002.png")), qPrintable(second));
    QVERIFY(first != second);

    // 覆盖模式：固定在基准名 snap.png 上反复写（不带自动序号）
    node.setParam(QStringLiteral("overwrite"), true);
    node.execute();
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    const QString overwritePath = node.getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(overwritePath.endsWith(QStringLiteral("snap.png")), qPrintable(overwritePath));
    node.execute();
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    QCOMPARE(node.getParam(QStringLiteral("lastSavedPath")).toString(), overwritePath);

    // 无输入图必须判红，不能留下旧的成功状态
    OutputImageNode empty;
    empty.init();
    empty.setParam(QStringLiteral("saveDir"), tmp.path());
    empty.execute();
    QVERIFY2(!empty.getParam(QStringLiteral("moduleStatus")).toBool(), "无输入图却判绿");
    QVERIFY2(!empty.getParam(QStringLiteral("lastError")).toString().isEmpty(), "无输入图没有原因");
}

void NodeCoreTest::testImageFilesSupportChinesePath()
{
    // 工位电脑的方案目录/产品名常含中文。cv::imwrite/imread 在 Windows 上按 ANSI 代码页解释
    // 路径，直接喂 UTF-8 会写到乱码文件名（且返回成功）或直接失败；这里核对真实落点。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dir = tmp.filePath(QStringLiteral("产品甲/不良图像"));
    const cv::Mat img(8, 6, CV_8UC3, cv::Scalar(12, 34, 56));
    auto imgObj = QSharedPointer<DataObject>::create();
    imgObj->setImage(OpencvUtil::matToImage(img));

    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), dir);
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("划痕"));
    node.setParam(QStringLiteral("overwrite"), false);
    for (int i = 1; i <= 2; ++i) {
        node.setInputData(0, imgObj);
        QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
        QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
        const QString expected = QDir(dir).filePath(QStringLiteral("划痕_%1.png").arg(i, 3, 10, QLatin1Char('0')));
        QVERIFY2(QFileInfo::exists(expected), qPrintable(expected));
        QCOMPARE(QFileInfo(node.getParam(QStringLiteral("lastSavedPath")).toString()).fileName(),
                 QFileInfo(expected).fileName());
    }
    // 目录里只能有这两张：多出来的就是乱码文件名或残留临时文件
    QCOMPARE(QDir(dir).entryList(QDir::Files).size(), 2);

    // 读取侧（模板/黄金图共用 ModelCache）：同一中文路径必须读得回来且像素一致
    const cv::Mat back = ModelCache::imageFor(QDir(dir).filePath(QStringLiteral("划痕_001.png")),
                                              cv::IMREAD_COLOR);
    QVERIFY2(!back.empty(), "中文路径的模板图读不回来");
    QCOMPARE(back.size(), img.size());
    QCOMPARE(cv::norm(back, img, cv::NORM_INF), 0.0);
}

void NodeCoreTest::testImageFileWriteFailureKeepsOldFile()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("模板.png"));
    const cv::Mat first(8, 8, CV_8UC1, cv::Scalar(10));
    const cv::Mat second(8, 8, CV_8UC1, cv::Scalar(200));
    QString why;
    QVERIFY2(ImageFileIO::write(path, first, &why), qPrintable(why));
    QVERIFY2(ImageFileIO::write(path, second, &why), qPrintable(why));
    QCOMPARE(int(ImageFileIO::read(path, cv::IMREAD_UNCHANGED).at<uchar>(0, 0)), 200);

    // 只读文件替换失败：必须报原因，且旧图完好
    QVERIFY(QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::ReadUser));
    QVERIFY(!ImageFileIO::write(path, first, &why));
    QVERIFY(!why.isEmpty());
    QVERIFY(QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::ReadUser
                                            | QFileDevice::WriteOwner | QFileDevice::WriteUser));
    QCOMPARE(int(ImageFileIO::read(path, cv::IMREAD_UNCHANGED).at<uchar>(0, 0)), 200);

    // 不认识的格式、空图、不存在的文件：报原因，不留垃圾文件
    const QString bad = tmp.filePath(QStringLiteral("图.abc"));
    QVERIFY(!ImageFileIO::write(bad, first, &why));
    QVERIFY(!why.isEmpty() && !QFileInfo::exists(bad));
    QVERIFY(!ImageFileIO::write(path, cv::Mat(), &why));
    QVERIFY(!why.isEmpty());
    QVERIFY(ImageFileIO::read(tmp.filePath(QStringLiteral("没有.png")), cv::IMREAD_COLOR, &why).empty());
    QVERIFY(!why.isEmpty());
}

namespace {

QSharedPointer<DataObject> smallImageObject()
{
    auto object = QSharedPointer<DataObject>::create();
    object->setImage(OpencvUtil::matToImage(cv::Mat(8, 6, CV_8UC3, cv::Scalar(12, 34, 56))));
    return object;
}

int countFiles(const QString &root, const QString &pattern)
{
    int count = 0;
    QDirIterator it(root, {pattern}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        ++count;
    }
    return count;
}

void writeSmallFile(const QString &path, const QByteArray &content = QByteArrayLiteral("image"))
{
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(content), content.size());
}

} // namespace

void NodeCoreTest::testOutputImageSaveConditions()
{
    // 对标 VM 4.4「输出图像」：触发变量 + 保存条件决定存不存，文件名带 OK/NG。
    enum { All = 0, WhenOk = 1, WhenNg = 2, Never = 3 };
    struct Case { int condition; const char *trigger; const char *savedAs; };
    const Case cases[] = {
        {WhenNg, "false", "NG"}, {WhenNg, "0", "NG"},   {WhenNg, "true", ""},
        {WhenOk, "true", "OK"},  {WhenOk, "1", "OK"},   {WhenOk, "NG", ""},
        {All, "false", "NG"},    {All, "ok", "OK"},     {Never, "true", ""},
    };
    for (const Case &c : cases) {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        OutputImageNode node;
        node.init();
        node.setParam(QStringLiteral("saveDir"), tmp.path());
        node.setParam(QStringLiteral("namePattern"), QStringLiteral("snap"));
        node.setParam(QStringLiteral("triggerSave"), true);
        node.setParam(QStringLiteral("saveCondition"), c.condition);
        node.setParam(QStringLiteral("triggerVar"), QString::fromLatin1(c.trigger));
        node.setInputData(0, smallImageObject());
        const QString what = QStringLiteral("条件=%1 触发=%2").arg(c.condition)
                                 .arg(QString::fromLatin1(c.trigger));
        QVERIFY2(node.execute(), qPrintable(what + node.getParam(QStringLiteral("lastError")).toString()));
        QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
        QVERIFY2(node.getOutputImage().IsInitialized(), "不存图时图像也必须照常传给下游");
        const QString verdict = QString::fromLatin1(c.savedAs);
        if (verdict.isEmpty()) {
            QCOMPARE(countFiles(tmp.path(), QStringLiteral("*.png")), 0);
            QVERIFY2(!node.getParam(QStringLiteral("saveNote")).toString().isEmpty(),
                     "没存图必须说明原因");
            QVERIFY(node.getParam(QStringLiteral("lastSavedPath")).toString().isEmpty());
        } else {
            const QString expected = tmp.filePath(QStringLiteral("%1/snap_%1_001.png").arg(verdict));
            QVERIFY2(QFileInfo::exists(expected), qPrintable(what + expected));
            QCOMPARE(countFiles(tmp.path(), QStringLiteral("*.png")), 1);
        }
    }

    // 没设触发变量、变量认不出：判红说明原因，不能猜一个判定
    for (const QString &bad : {QString(), QStringLiteral("nan"), QStringLiteral("划痕")}) {
        QTemporaryDir tmp;
        OutputImageNode node;
        node.init();
        node.setParam(QStringLiteral("saveDir"), tmp.path());
        node.setParam(QStringLiteral("triggerSave"), true);
        node.setParam(QStringLiteral("saveCondition"), WhenNg);
        node.setParam(QStringLiteral("triggerVar"), bad);
        node.setInputData(0, smallImageObject());
        QVERIFY2(!node.execute(), qPrintable(bad));
        QVERIFY(!node.getParam(QStringLiteral("lastError")).toString().isEmpty());
        QCOMPARE(countFiles(tmp.path(), QStringLiteral("*.png")), 0);
    }

    // 存图使能关闭：只传图；日期目录与 jpg 质量生效
    QTemporaryDir tmp;
    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("snap"));
    node.setParam(QStringLiteral("saveEnable"), false);
    node.setInputData(0, smallImageObject());
    QVERIFY(node.execute());
    QCOMPARE(countFiles(tmp.path(), QStringLiteral("*")), 0);

    cv::Mat noise(64, 64, CV_8UC1);
    cv::randu(noise, 0, 255);
    auto noisy = QSharedPointer<DataObject>::create();
    noisy->setImage(OpencvUtil::matToImage(noise));
    node.setParam(QStringLiteral("saveEnable"), true);
    node.setParam(QStringLiteral("dateDir"), true);
    node.setParam(QStringLiteral("format"), 2);
    qint64 sizes[2] = {0, 0};
    const int qualities[2] = {10, 100};
    for (int i = 0; i < 2; ++i) {
        node.setParam(QStringLiteral("jpegQuality"), qualities[i]);
        node.setInputData(0, noisy);
        QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
        QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
        const QString saved = node.getParam(QStringLiteral("lastSavedPath")).toString();
        QVERIFY2(QRegularExpression(QStringLiteral("/\\d{6}/\\d{8}/snap_00\\d\\.jpg$")).match(saved).hasMatch(),
                 qPrintable(saved));
        sizes[i] = QFileInfo(saved).size();
    }
    QVERIFY2(sizes[0] > 0 && sizes[0] < sizes[1], "图片压缩质量没有生效");

    // 存图使能开着但本轮被条件过滤：过期图仍要按天数清理，不能等存图成功才清
    {
        QTemporaryDir filteredTmp;
        QVERIFY(filteredTmp.isValid());
        const QString expired = filteredTmp.filePath(QStringLiteral("过期.png"));
        writeSmallFile(expired);
        QVERIFY(SavedImageLedger::record(filteredTmp.path(), expired,
                                         QDate::currentDate().addDays(-10)));
        OutputImageNode filtered;
        filtered.init();
        filtered.setParam(QStringLiteral("saveDir"), filteredTmp.path());
        filtered.setParam(QStringLiteral("namePattern"), QStringLiteral("snap"));
        filtered.setParam(QStringLiteral("triggerSave"), true);
        filtered.setParam(QStringLiteral("saveCondition"), WhenNg);
        filtered.setParam(QStringLiteral("triggerVar"), QStringLiteral("true"));   // OK：不满足 NG 保存
        filtered.setParam(QStringLiteral("maxSaveDays"), 3);
        filtered.setInputData(0, smallImageObject());
        QVERIFY2(filtered.execute(),
                 qPrintable(filtered.getParam(QStringLiteral("lastError")).toString()));
        QCOMPARE(countFiles(filteredTmp.path(), QStringLiteral("snap*.png")), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(expired), 5000);
    }
}

void NodeCoreTest::testOutputImageSequenceContinues()
{
    // 序号从上次位置继续，不再每次从 1 探测；被清理掉的旧序号不会立刻复用。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("snap"));
    for (int i = 1; i <= 3; ++i) {
        node.setInputData(0, smallImageObject());
        QVERIFY(node.execute());
    }
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    QVERIFY(QFile::remove(tmp.filePath(QStringLiteral("snap_001.png"))));
    node.setInputData(0, smallImageObject());
    QVERIFY(node.execute());
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    QVERIFY(QFileInfo::exists(tmp.filePath(QStringLiteral("snap_004.png"))));

    // 别的程序占了下一个序号：跳过，不覆盖
    writeSmallFile(tmp.filePath(QStringLiteral("snap_005.png")), QByteArrayLiteral("other"));
    node.setInputData(0, smallImageObject());
    QVERIFY(node.execute());
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    QVERIFY(QFileInfo::exists(tmp.filePath(QStringLiteral("snap_006.png"))));
    QCOMPARE(QFileInfo(tmp.filePath(QStringLiteral("snap_005.png"))).size(), qint64(5));

    // 换命名规则后从 1 重新开始
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("other"));
    node.setInputData(0, smallImageObject());
    QVERIFY(node.execute());
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    QVERIFY(QFileInfo::exists(tmp.filePath(QStringLiteral("other_001.png"))));
}

void NodeCoreTest::testOutputImageDiskPolicy()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QStorageInfo storage(tmp.path());
    const double gb = 1024.0 * 1024.0 * 1024.0;
    const double freeGb = double(storage.bytesAvailable()) / gb;
    const double totalGb = double(storage.bytesTotal()) / gb;
    if (totalGb - freeGb < 1.0)
        QSKIP("测试盘几乎全空，构造不出「剩余空间不足」");

    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("snap"));
    node.setParam(QStringLiteral("minFreeGB"), 0.0);
    for (int i = 0; i < 3; ++i) {
        node.setInputData(0, smallImageObject());
        QVERIFY(node.execute());
    }
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    const QString foreign = tmp.filePath(QStringLiteral("客户自己的图.png"));
    writeSmallFile(foreign);

    // 停止存储：判红说明原因，已有图片一张不动
    node.setParam(QStringLiteral("minFreeGB"), (freeGb + totalGb) / 2.0);
    node.setInputData(0, smallImageObject());
    QVERIFY(!node.execute());
    QVERIFY(!node.getParam(QStringLiteral("lastError")).toString().isEmpty());
    QCOMPARE(countFiles(tmp.path(), QStringLiteral("snap*.png")), 3);

    // 盘满时过期图也要清，否则存图永远恢复不了；没过期的不动
    const QString expired = tmp.filePath(QStringLiteral("过期.png"));
    writeSmallFile(expired);
    QVERIFY(SavedImageLedger::record(tmp.path(), expired, QDate::currentDate().addDays(-10)));
    node.setParam(QStringLiteral("maxSaveDays"), 3);
    node.setInputData(0, smallImageObject());
    QVERIFY(!node.execute());
    QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(expired), 5000);
    QCOMPARE(countFiles(tmp.path(), QStringLiteral("snap*.png")), 3);

    // 设定值超过磁盘总容量：清多少都没用，不能把历史图删光
    node.setParam(QStringLiteral("storageMode"), 1);
    node.setParam(QStringLiteral("minFreeGB"), totalGb + 1.0);
    node.setInputData(0, smallImageObject());
    QVERIFY(!node.execute());
    QCOMPARE(countFiles(tmp.path(), QStringLiteral("snap*.png")), 3);

    // 覆盖存储：清掉登记过的旧图后仍不足，判红；别人的文件必须还在
    node.setParam(QStringLiteral("minFreeGB"), (freeGb + totalGb) / 2.0);
    node.setInputData(0, smallImageObject());
    QVERIFY(!node.execute());
    QCOMPARE(countFiles(tmp.path(), QStringLiteral("snap*.png")), 0);
    QVERIFY(QFileInfo::exists(foreign));
}

void NodeCoreTest::testSavedImageLedgerOnlyRemovesOwnFiles()
{
    QTemporaryDir tmp;
    QTemporaryDir outside;
    QVERIFY(tmp.isValid() && outside.isValid());
    const QString root = tmp.path();
    const QDate today(2026, 12, 27);
    const auto add = [&root](const QString &relative, const QDate &day) {
        const QString path = QDir(root).filePath(relative);
        writeSmallFile(path);
        return SavedImageLedger::record(root, path, day);
    };
    QVERIFY(add(QStringLiteral("202612/20261220/旧图.png"), today.addDays(-7)));
    QVERIFY(add(QStringLiteral("改过.png"), today.addDays(-7)));
    QVERIFY(add(QStringLiteral("刚好三天.png"), today.addDays(-3)));
    QVERIFY(add(QStringLiteral("今天.png"), today));
    writeSmallFile(QDir(root).filePath(QStringLiteral("没登记.png")));
    writeSmallFile(QDir(root).filePath(QStringLiteral("改过.png")), QByteArrayLiteral("edited by user"));
    const QString outsideFile = outside.filePath(QStringLiteral("外面.png"));
    writeSmallFile(outsideFile);
    QVERIFY2(!SavedImageLedger::record(root, outsideFile, today.addDays(-7)), "目录外的文件不得登记");

    QCOMPARE(SavedImageLedger::purgeOlderThan(root, 0, today), 0);   // 0 = 不清理
    QCOMPARE(SavedImageLedger::purgeOlderThan(root, 3, today), 1);
    QVERIFY(!QFileInfo::exists(QDir(root).filePath(QStringLiteral("202612"))));   // 空日期目录一并收掉
    for (const QString &kept : {QStringLiteral("改过.png"), QStringLiteral("刚好三天.png"),
                                QStringLiteral("今天.png"), QStringLiteral("没登记.png")})
        QVERIFY2(QFileInfo::exists(QDir(root).filePath(kept)), qPrintable(kept));
    QVERIFY(QFileInfo::exists(outsideFile));

    // 按空间回收：从最旧的开始，删到够用为止
    for (int i = 0; i < 5; ++i)
        QVERIFY(add(QStringLiteral("批%1.png").arg(i), today.addDays(-2)));
    int budget = 2;
    QCOMPARE(SavedImageLedger::reclaim(root, [&budget]() { return budget-- <= 0; }, 100), 1);
    QVERIFY(!QFileInfo::exists(QDir(root).filePath(QStringLiteral("刚好三天.png"))));
    QCOMPARE(SavedImageLedger::reclaim(root, []() { return false; }, 2), 2);
    QCOMPARE(countFiles(root, QStringLiteral("批*.png")), 3);
    QCOMPARE(SavedImageLedger::reclaim(root, []() { return false; }, 100), 4);   // 剩余 3 张 + 今天
    QCOMPARE(countFiles(root, QStringLiteral("*.png")), 2);   // 改过的、没登记的

    // 图清光后，OK/NG 目录和当天目录要留着：别的模块可能刚建好正要写
    const QString todayDir = QStringLiteral("NG/")
        + QDate::currentDate().toString(QStringLiteral("yyyyMM/yyyyMMdd"));
    QVERIFY(add(todayDir + QStringLiteral("/a.png"), today.addDays(-9)));
    QVERIFY(add(QStringLiteral("OK/b.png"), today.addDays(-9)));
    QCOMPARE(SavedImageLedger::purgeOlderThan(root, 3, today), 2);
    QVERIFY(QFileInfo::exists(QDir(root).filePath(todayDir)));
    QVERIFY(QFileInfo::exists(QDir(root).filePath(QStringLiteral("OK"))));

    // 超过一批（200 张）也要清完
    for (int i = 0; i < 450; ++i)
        QVERIFY(add(QStringLiteral("量/%1.png").arg(i), today.addDays(-9)));
    QCOMPARE(SavedImageLedger::purgeOlderThan(root, 3, today), 450);
}

void NodeCoreTest::testMvsSetFilePathSwitchesToLocalMode()
{
    // P10 复核：公开 setFilePath() 原只写成员不切模式，外部脚本/API 设路径后节点仍停 CAMERA
    // 静默读不出图；现委托 setParam 与面板同义。切源清缓存亦在此一并钉住。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QImage img(16, 12, QImage::Format_Grayscale8);
    img.fill(128);
    QVERIFY(img.save(dir.filePath(QStringLiteral("a.png"))));

    MvsImageSourceNode node;
    node.init();
    QVERIFY2(!node.isLocalFileSource(), "新节点默认相机源");

    node.setFilePath(dir.filePath(QStringLiteral("a.png")));
    QVERIFY2(node.isLocalFileSource(), "公开 setFilePath 必须切到本地文件模式");
    QCOMPARE(node.localImageFiles().size(), 1);

    // 切到相机再切回：旧图清单必须清掉，空 filePath 下不得残留
    node.setParam(QStringLiteral("sourceType"), MvsImageSourceNode::CAMERA);
    QVERIFY2(!node.isLocalFileSource(), "切到相机源");
    node.setParam(QStringLiteral("sourceType"), MvsImageSourceNode::LOCAL_FILE);
    QVERIFY2(node.localImageFiles().isEmpty(), "切源后旧图清单必须清空，不得残留");
}

void NodeCoreTest::testOutputImagePercentNExpands()
{
    // P10 复核：默认命名规则含 %n，原实现只替换日期/时间，写出带字面量 %n 的文件名。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("IMG_%yyyyMMdd%_%HHmmss%_%n"));
    node.setParam(QStringLiteral("format"), 0);
    node.setParam(QStringLiteral("overwrite"), false);

    cv::Mat img(8, 6, CV_8UC3, cv::Scalar(12, 34, 56));
    auto imgObj = QSharedPointer<DataObject>::create();
    imgObj->setImage(OpencvUtil::matToImage(img));
    node.setInputData(0, imgObj);
    QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    const QString first = node.getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(!first.contains(QLatin1Char('%')), qPrintable(first));
    QVERIFY2(first.contains(QStringLiteral("_001.png")) || first.contains(QStringLiteral("_002.png")),
             qPrintable(first));   // %n 展开为序号（不是日期占位的 001，而是序列位）

    // 第二次运行：%n 应推进到下一个空闲序号，不覆盖第一次
    auto imgObj2 = QSharedPointer<DataObject>::create();
    imgObj2->setImage(OpencvUtil::matToImage(img));
    node.setInputData(0, imgObj2);
    QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    const QString second = node.getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(second != first && !second.contains(QLatin1Char('%')), qPrintable(second));
    QVERIFY2(QFileInfo::exists(first) && QFileInfo::exists(second), "两次都应留下独立文件");
}

void NodeCoreTest::testImageFrameCarriesFrameInfo()
{
    // WS-21：帧信息跟着图像走——ImageFrame 值拷贝带帧信息、清空复位；本地图源写入帧号/时间戳/
    // 相机号/有效位深；算子输出继承输入帧信息；存图命名 %f 展开帧号。
    FrameInfo info;
    QVERIFY(info.isEmpty());
    info.frameNumber = 42;
    info.timestampMs = 1700000000000LL;
    info.cameraId = QStringLiteral("Camera1");
    info.triggerId = 7;
    info.validBits = 12;
    QVERIFY(!info.isEmpty());

    cv::Mat mat(4, 4, CV_16UC1, cv::Scalar(4095));
    ImageFrame frame(mat);
    QVERIFY(!frame.hasFrameInfo());
    frame.setFrameInfo(info);
    ImageFrame copy = frame;   // 值拷贝（浅共享像素）帧信息一起走
    QCOMPARE(copy.frameNumber(), quint64(42));
    QCOMPARE(copy.timestampMs(), qint64(1700000000000LL));
    QCOMPARE(copy.cameraId(), QStringLiteral("Camera1"));
    QCOMPARE(copy.triggerId(), quint64(7));
    QCOMPARE(copy.validBits(), 12);
    copy.clear();
    QVERIFY(!copy.hasFrameInfo());
    QVERIFY(frame.hasFrameInfo());   // 拷贝清空不影响原帧

    // 本地图源：帧号=文件序号（1 起），相机号=file，有效位深=8，时间戳=文件修改时间。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString imgPath = tmp.path() + QStringLiteral("/frame.png");
    {
        cv::Mat img(8, 6, CV_8UC1, cv::Scalar(90));
        QVERIFY(OpencvUtil::imageToQImage(ImageFrame(img)).save(imgPath));
    }
    MvsImageSourceNode source;
    source.init();
    source.setParam(QStringLiteral("filePath"), imgPath);
    QVERIFY2(source.execute(), qPrintable(source.getParam(QStringLiteral("lastError")).toString()));
    const ConstDataObjectPtr sourceOut = source.getOutputData(0);
    QVERIFY(sourceOut);
    const ImageFrame sourceImage = sourceOut->getImage();
    QVERIFY2(sourceImage.hasFrameInfo(), "本地图源输出必须带帧信息");
    QCOMPARE(sourceImage.frameNumber(), quint64(1));
    QCOMPARE(sourceImage.cameraId(), QStringLiteral("file"));
    QCOMPARE(sourceImage.validBits(), 8);
    QVERIFY(sourceImage.timestampMs() > 0);

    // 算子输出继承输入帧信息（形态学输出图自己没带帧信息）。
    OpencvMorphNode morph;
    morph.init();
    morph.setInputData(0, sourceOut);
    QVERIFY2(morph.execute(), qPrintable(morph.getParam(QStringLiteral("lastError")).toString()));
    const ConstDataObjectPtr morphOut = morph.getOutputData(0);
    QVERIFY(morphOut);
    const ImageFrame morphImage = morphOut->getImage();
    QVERIFY2(morphImage.hasFrameInfo(), "算子输出必须继承输入帧信息");
    QCOMPARE(morphImage.frameNumber(), quint64(1));
    QCOMPARE(morphImage.cameraId(), QStringLiteral("file"));
    QCOMPARE(morphImage.validBits(), 8);
    QCOMPARE(morphImage.timestampMs(), sourceImage.timestampMs());

    // WS-22：触发号从执行器轮次身份传到帧信息——外部触发轮（triggerId>0）写进帧信息；
    // 无外部触发（triggerId=0）保持 0，不拿采集端口的轮级关联令牌冒充触发号。
    {
        auto execToken = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = execToken->executor();
        QVERIFY(exec);
        exec->setFlowScene(nullptr);
        auto ctx = FlowExecutor::currentContext();
        QVERIFY(ctx);
        ctx->setRoundIdentity(QStringLiteral("run-trigger"), 5, 42);
        MvsImageSourceNode triggered;
        triggered.init();
        triggered.setParam(QStringLiteral("filePath"), imgPath);
        QVERIFY2(triggered.execute(),
                 qPrintable(triggered.getParam(QStringLiteral("lastError")).toString()));
        const ConstDataObjectPtr triggeredOut = triggered.getOutputData(0);
        QVERIFY(triggeredOut);
        QCOMPARE(triggeredOut->getImage().triggerId(), quint64(42));
        ctx->setRoundIdentity(QStringLiteral("run-trigger"), 6, 0);
        QVERIFY2(triggered.execute(),
                 qPrintable(triggered.getParam(QStringLiteral("lastError")).toString()));
        QCOMPARE(triggered.getOutputData(0)->getImage().triggerId(), quint64(0));
        ctx->setRoundIdentity(QString(), 0, 0);
    }

    // 存图命名 %f 展开帧号（从图像帧信息取）。
    OutputImageNode saver;
    saver.init();
    saver.setParam(QStringLiteral("saveDir"), tmp.path());
    saver.setParam(QStringLiteral("namePattern"), QStringLiteral("part_%f_%n"));
    saver.setParam(QStringLiteral("format"), 0);
    saver.setInputData(0, morphOut);
    QVERIFY2(saver.execute(), qPrintable(saver.getParam(QStringLiteral("lastError")).toString()));
    QVERIFY2(waitImageSaves(), "存图队列未在 5 秒内写完");
    const QString saved = saver.getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(saved.contains(QStringLiteral("part_1_")), qPrintable(saved));
    QVERIFY2(!saved.contains(QLatin1Char('%')), qPrintable(saved));
}

// S2 复核：process() 早退只写 lastError 不写 moduleStatus 的算子，上一轮成功留下的
// moduleStatus=true 会让本轮失败在结果表/文本显示里仍被当成 OK。唯一入口须收口。
void NodeCoreTest::testFailedRoundClearsStaleModuleStatus()
{
    ChannelSplitNode node;
    node.init();
    auto img = QSharedPointer<DataObject>::create();
    img->setImage(OpencvUtil::matToImage(cv::Mat(8, 8, CV_8UC3, cv::Scalar(10, 20, 30))));
    node.setInputData(0, img);
    QVERIFY2(node.execute(), "有效三通道图应执行成功");
    QVERIFY(node.getParam(QStringLiteral("moduleStatus")).toBool());

    node.setInputData(0, QSharedPointer<DataObject>());   // 下一轮无输入 → process 早退 false
    QVERIFY2(!node.execute(), "无输入必须判失败");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "失败轮不得沿用上一轮遗留的 moduleStatus=true");
}

void NodeCoreTest::algorithmContractFixture()
{
    const QString path = QFINDTESTDATA("fixtures/algorithm/contract-v1.json");
    QFile file(path);
    QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(path));
    QJsonParseError parseError;
    const auto doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    QCOMPARE(parseError.error, QJsonParseError::NoError);
    const auto root = doc.object();
    QCOMPARE(root.value(QStringLiteral("version")).toInt(), 1);

    const auto imageSpec = root.value(QStringLiteral("image")).toObject();
    const auto rect = imageSpec.value(QStringLiteral("whiteRect")).toArray();
    cv::Mat img(imageSpec.value(QStringLiteral("height")).toInt(),
                imageSpec.value(QStringLiteral("width")).toInt(), CV_8UC1, cv::Scalar(0));
    cv::rectangle(img, cv::Rect(rect.at(0).toInt(), rect.at(1).toInt(),
                                rect.at(2).toInt(), rect.at(3).toInt()),
                  cv::Scalar(255), cv::FILLED);

    const auto applyParams = [](OpencvThresholdNode &node, const QJsonObject &params) {
        for (auto it = params.constBegin(); it != params.constEnd(); ++it)
            node.setParam(it.key(), it.value().toVariant());
    };

    const auto cases = root.value(QStringLiteral("successCases")).toArray();
    QCOMPARE(cases.size(), qsizetype(2));
    for (const auto &value : cases) {
        const auto row = value.toObject();
        OpencvThresholdNode node;
        node.init();
        applyParams(node, row.value(QStringLiteral("params")).toObject());
        node.setInputImage(OpencvUtil::matToImage(img));
        node.run(false);
        const QString id = row.value(QStringLiteral("id")).toString();
        const auto expect = row.value(QStringLiteral("expect")).toObject();
        QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
                 qPrintable(id + QStringLiteral(" moduleStatus")));
        QCOMPARE(node.getParam(QStringLiteral("foregroundPixels")).toInt(),
                 expect.value(QStringLiteral("foregroundPixels")).toInt());
        const char *doubleKeys[] = {"roiCenterX", "roiCenterY", "roiWidth", "roiHeight", "roiAngle"};
        for (const char *key : doubleKeys) {
            const QString k = QString::fromLatin1(key);
            QVERIFY2(qAbs(node.getParam(k).toDouble() - expect.value(k).toDouble()) < 1e-9,
                     qPrintable(id + QStringLiteral(" ") + k));
        }
    }

    const auto failures = root.value(QStringLiteral("failureCases")).toArray();
    QCOMPARE(failures.size(), qsizetype(1));
    for (const auto &value : failures) {
        const auto row = value.toObject();
        OpencvThresholdNode node;
        node.init();
        applyParams(node, row.value(QStringLiteral("params")).toObject());
        if (row.value(QStringLiteral("setInput")).toBool())
            node.setInputImage(OpencvUtil::matToImage(img));
        // 缺输入必须走真实执行路径 process()，不能只测裸 run()
        node.process();
        QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool()
                 == row.value(QStringLiteral("expectModuleStatus")).toBool(),
                 qPrintable(row.value(QStringLiteral("id")).toString()
                            + QStringLiteral(" moduleStatus")));
        const QString lastError = node.getParam(QStringLiteral("lastError")).toString();
        QVERIFY2(lastError.isEmpty() != row.value(QStringLiteral("expectErrorNonEmpty")).toBool(),
                 qPrintable(row.value(QStringLiteral("id")).toString()
                            + QStringLiteral(" lastError=") + lastError));
    }
}

void NodeCoreTest::testNodesDoNotModifyInputImage()
{
    // WS-20：逐个算子确认没有改写输入图。只读算子走零拷贝视图后，任何就地写都会污染
    // 上游已发布帧；这里对注册表里全部图像处理/形状分析/测量算子喂已知输入图（三通道与
    // 灰度各一遍，逻辑槽里的第二张图也喂），执行后逐字节核对每张输入图都未变（节点因
    // 缺参数/缺模型判红不影响本断言）。
    registerAllNodes();
    auto makePattern = [](int rows, int cols, int type, int seed) {
        cv::Mat m(rows, cols, type);
        for (int y = 0; y < rows; ++y) {
            for (int x = 0; x < cols; ++x) {
                if (type == CV_8UC1)
                    m.at<uchar>(y, x) = uchar((x * 7 + y * 3 + seed) & 0xff);
                else
                    m.at<cv::Vec3b>(y, x) = cv::Vec3b(uchar((x * 7 + y * 3 + seed) & 0xff),
                                                      uchar((x * 5 + y * 11 + seed) & 0xff),
                                                      uchar((x * 13 + y + seed) & 0xff));
            }
        }
        return m;
    };
    auto bytesOf = [](const cv::Mat &m) {
        return QByteArray(reinterpret_cast<const char *>(m.data),
                          int(m.total() * m.elemSize()));
    };
    int executed = 0;
    for (const NodeRegistration &reg : NodeRegistry::instance().all()) {
        if (reg.category != NodeBase::IMAGE_PROCESSING && reg.category != NodeBase::SHAPE_ANALYSIS
            && reg.category != NodeBase::MEASUREMENT) {
            continue;
        }
        for (int pass = 0; pass < 2; ++pass) {
            const int type = pass == 0 ? CV_8UC3 : CV_8UC1;
            const QString passName = pass == 0 ? QStringLiteral("三通道") : QStringLiteral("灰度");
            cv::Mat first = makePattern(24, 32, type, 1);
            cv::Mat second = makePattern(24, 32, type, 97);
            const QByteArray firstBefore = bytesOf(first);
            const QByteArray secondBefore = bytesOf(second);
            std::unique_ptr<NodeBase> node(NodeRegistry::instance().createById(reg.id, nullptr));
            if (!node)
                break;
            node->init();
            const int inCount = node->logicalInputPortCount();
            for (int i = 0; i < inCount; ++i) {
                const PortDataType t = (i < node->inputPorts().size())
                                           ? node->inputPorts()[i]->dataType()
                                           : node->inputSlotType(i);
                if (i >= node->inputPorts().size() && t != PortDataType::Image)
                    continue;
                auto obj = QSharedPointer<DataObject>::create();
                obj->setImage(OpencvUtil::matToImage(i == 0 ? first : second));
                node->setInputData(i, obj);
            }
            node->execute();
            ++executed;
            QVERIFY2(bytesOf(first) == firstBefore,
                     qPrintable(QStringLiteral("算子改写了输入图：%1（%2）").arg(reg.id).arg(passName)));
            QVERIFY2(bytesOf(second) == secondBefore,
                     qPrintable(QStringLiteral("算子改写了第二输入图：%1（%2）").arg(reg.id).arg(passName)));
        }
    }
    QVERIFY2(executed >= 40, qPrintable(QStringLiteral("执行的算子过少：%1").arg(executed)));
}

QTEST_MAIN(NodeCoreTest)
#include "node_core_test.moc"
