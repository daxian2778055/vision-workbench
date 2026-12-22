// 全节点 execute() 冒烟门禁（P0-1 的回归锁）
//
// 背景：HalconNode::init() 把 moduleStatus 初值化为 false，而本族多数节点的 run() 只在失败
// 分支写 false、成功路径从不写位 ⇒ 这些算子被拖进流程即恒判失败（m_stopOnFailure 默认 true
// 还会中断整条流程）。2026-09-25 实测：修复前 63 个可脱机执行的注册节点里 **34 个恒判失败**，
// 其中 23 个是纯契约缺陷（把成功默认值交给基类后即翻正），其余 11 个是"缺外部资源/图里没结果"
// 的真实失败。
//
// 本用例把六件事钉住，全部走 NodeRegistry（新增算子自动进覆盖面，不需要再补用例）：
//   ① 默认参数 + 一张合成图 ⇒ execute() 必须成功，并且"对外承诺图像"的 0 号输出端口必须有
//      真实产出（只判 execute() 抓不到 run() 里 Clear() 后 return 的静默绿灯，见 S-1）；
//   ② 声明了 Image 输入端口的节点，本轮没有图像 ⇒ execute() 必须失败（不许静默绿灯）；
//   ③ 缺模型/未教学的节点 ⇒ 必须显式失败（防"成功默认值"被改成"永不失败"）；
//   ④ 有 ≥2 路 Image 输入端口的节点喂进尺寸不符的两路图 ⇒ 不许"成功且零产出"（专门走 Clear() 分支）；
//   ⑤ 跳过清单与注册表自洽 ⇒ 算子改名/注销时覆盖面缩水必须变红，而不是静默退出覆盖面；
//   ⑥ W-2 数据侧孪生：没有 Image 输入端口的数据节点空载 ⇒ 必须失败并写 moduleStatus=false、
//      清空输出；同时反向钉住"有效输入必须仍成功"和 Delay 的豁免（否则"空载必红"可能只是
//      恰好和"无条件失败"撞在一起）。
// 另：两侧守卫本体都由测试内探针节点做直接回归锁（图像侧：只 Clear() / 默认透传 / 覆写豁免；
// 数据侧：空载 / 有输入零产出 / 正常产出 / 覆写豁免），不依赖"恰好有真实节点走到该分支"
// ——见 outputGuardShapesBehaveAsContracted 与 dataGuardShapesBehaveAsContracted。
#include <QtTest/QtTest>
#include <QHash>
#include <QSet>
#include <QStringList>

#include "NodeRegistry.h"
#include "NodeBase.h"
#include "HalconNode.h"
#include "FormulaNode.h"
#include "FilterNode.h"
#include "SortNode.h"
#include "CounterNode.h"
#include "ClassifyNode.h"
#include "FormatNode.h"
#include "BlurNode.h"
#include "ChannelMergeNode.h"
#include "ChannelSplitNode.h"
#include "ColorConversionNode.h"
#include "ContrastStretchNode.h"
#include "ConvertImageNode.h"
#include "GrayStretchNode.h"
#include "HistogramEqualizeNode.h"
#include "ImageDivNode.h"
#include "ImageInvertNode.h"
#include "ImageSubNode.h"
#include "MedianFilterNode.h"
#include "MirrorNode.h"
#include "ResizeNode.h"
#include "SharpenNode.h"
#include "TranslateImageNode.h"
#include "Port.h"
#include "DataObject.h"
#include "OpencvUtil.h"
#include "AppDatabase.h"     // P1：「数据记录」算子真写库，本套件得给它一条可用的连接
#include "FlowExecutor.h"    // r19 P1-1：落库失败兜底（spillBatchToDisk）的腿
#include "RecordNode.h"
#include "ProtocolParseNode.h"
#include "PointLineDistanceNode.h"
#include "PointCircleDistanceNode.h"
#include "DistanceMeasureNode.h"
#include "DistanceNode.h"
#include "AngleMeasureNode.h"
#include "CaliperMeasureNode.h"
#include "LineLineMeasureNode.h"
#include "LineCircleMeasureNode.h"
#include "CircleCircleMeasureNode.h"
#include "FitLineNode.h"
#include "FitCircleNode.h"
#include "FindLineNode.h"
#include "FindCircleNode.h"
#include "OpencvFitLineNode.h"
#include "OpencvFitCircleNode.h"
#include "OpencvPixelStatsNode.h"
#include "OpencvThresholdNode.h"
#include "OpencvAdaptiveThresholdNode.h"
#include "OpencvMorphNode.h"
#include "OpencvEdgeNode.h"
#include "OpencvBlobNode.h"
#include "OpencvRotateNode.h"
#include "OpencvFeatureMatchNode.h"
#include "OpencvTemplateMatchNode.h"
#include "WriteFileNode.h"
#include "CameraIoNode.h"
#include "ConditionalNode.h"
#include "ScriptNode.h"
#include "OutputImageNode.h"
#include "LoopNode.h"
#include "DisplaySinkNode.h"
#include "CoordinateTransformNode.h"
#include "OpencvTrackNode.h"
#include "DnnDetectNode.h"
#include "ProjectPaths.h"
#include "CornerNode.h"
#include "OpencvQrNode.h"
#include "ZxingBarcodeNode.h"
#include "TesseractOcrNode.h"
#include "OpencvClassifyNode.h"
#include "OpencvTrackNode.h"
#include "DeepOcrNode.h"
#include "OpencvCropNode.h"
#include "OpencvImageArithNode.h"
#include "OpencvTrainClassifierNode.h"
#include "FeatureSearchNode.h"
#include "OpencvDefectNode.h"
#include "AnomalyDetectNode.h"
#include "PositionCorrectNode.h"
#include "CoordinateTransformNode.h"
#include "DnnInferNode.h"
#include "DnnDetectNode.h"
#include "ObjectCountingNode.h"
#include "NPointCalibNode.h"
#include "HandEyeCalibNode.h"
#include "OpencvCalibNode.h"
#include "OpencvCaliperNode.h"
#include "OpencvAngleNode.h"
#include "OpencvUndistortNode.h"
#include "CalibrationManager.h"
#include "ClassifierTrainer.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <opencv2/objdetect.hpp>
#include <QDateTime>
#include <QTemporaryDir>
#include <QLabel>
#include <QPushButton>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <HalconCpp.h>

#include <algorithm>
#include <functional>
#include <limits>
#include <memory>

namespace {

// 有结构的合成图：纯色图会把"合法地没有结果"与"契约缺陷"混在一起，分不清
cv::Mat makePart(int w = 64, int h = 64)
{
    cv::Mat img(h, w, CV_8UC1, cv::Scalar(40));
    cv::rectangle(img, cv::Rect(12, 12, 24, 18), cv::Scalar(210), cv::FILLED);
    cv::circle(img, cv::Point(46, 20), 8, cv::Scalar(130), cv::FILLED);
    cv::line(img, cv::Point(6, 52), cv::Point(58, 46), cv::Scalar(235), 2);
    return img;
}

// 需要设备 / 网络 / 磁盘副作用 / 真实解释器的节点：本门禁不执行（不是"判定通过"）
const QHash<QString, QString> kNeedsDeviceOrIo = {
    // P10 摘除 ImageReadNode：本地读图由 MVS 承担，跳过清单只留 MVS 一项
    {QStringLiteral("MvsImageSourceNode"), QStringLiteral("需 MVS 相机/本地文件")},
    // HalconImageSourceNode 已于 2026-11-08 移除注册（采集统一走 MVS），从跳过清单同步删除：
    // 保留会造成"跳过清单里有、注册表里没有"的 stale 项。
    {QStringLiteral("CameraIoNode"), QStringLiteral("需相机/GPIO 设备")},
    {QStringLiteral("SendDataNode"), QStringLiteral("需通讯对端")},
    {QStringLiteral("ReceiveDataNode"), QStringLiteral("需通讯对端（会等待）")},
    {QStringLiteral("WriteFileNode"), QStringLiteral("写盘副作用")},
    {QStringLiteral("OutputImageNode"), QStringLiteral("写盘副作用")},
    {QStringLiteral("ScriptNode"), QStringLiteral("启动外部解释器（超时/环境相关）")},
};

// 缺外部资源或图里没有可识别结果 ⇒ 必须显式失败的那批（同时是②③的反向守卫）
const QHash<QString, QString> kFailsWithoutResource = {
    {QStringLiteral("AnomalyDetectNode"), QStringLiteral("未教学，无基线模型")},
    {QStringLiteral("OpencvTrainClassifierNode"), QStringLiteral("无数据集目录")},
    {QStringLiteral("OpencvClassifyNode"), QStringLiteral("无分类模型文件")},
    {QStringLiteral("DnnInferNode"), QStringLiteral("无 ONNX 模型")},
    {QStringLiteral("DnnDetectNode"), QStringLiteral("无 ONNX 模型")},
    {QStringLiteral("DnnSegmentNode"), QStringLiteral("无 ONNX 模型")},
    {QStringLiteral("OpencvCalibNode"), QStringLiteral("无标定数据")},
    // 卡尺默认搜索线 (100,100)-(200,100) 落在 64×64 合成图之外：边界复制后剖面恒定 ⇒ 0 结果。
    // 无结果不再伪装成"成功测到 0 个"（见 OpencvCaliperNode 的结果数守卫），故如实入表；
    // 卡尺的成功路径由 calibrationAndMeasurementFailureCleanup 的白带真值专测覆盖。
    {QStringLiteral("OpencvCaliperNode"), QStringLiteral("默认卡尺线在合成图外 ⇒ 无结果（无结果判红）")},
    // 2D 换算标定族：默认参数下 pointsText 为空 ⇒ 点对不足。这两条失败路径原先只往 String 端口
    // 写一句人话就 return（不写 moduleStatus=false），冒烟会把"什么都没标定"当成功跑；
    // 归类依据见推进计划 §3.2 结论 D，数值与改坏自证见 CalibChainTest。
    {QStringLiteral("NPointCalibNode"), QStringLiteral("默认参数无点对 ⇒ 标定无输入（结论 D 修复后入表）")},
    {QStringLiteral("HandEyeCalibNode"), QStringLiteral("默认参数无点对 ⇒ 标定无输入（结论 D 修复后入表）")},
    // ③ 畸变校正（内参消费端）：默认从单例键 cam_params 读 9 元内参，本进程没跑过标定 ⇒ 无内参。
    // 让它"成功"的唯一办法是回退到手填默认值（fx=0）= 静默绿灯，所以这里判失败是诚实结果。
    // 键缺失/项数不足/非有限值的判红回归锁在 CalibChainTest 的 ③ 组用例里逐条钉。
    {QStringLiteral("OpencvUndistortNode"), QStringLiteral("单例无 cam_params ⇒ 无内参可用")},
    {QStringLiteral("OpencvQrNode"), QStringLiteral("合成图内无二维码 ⇒ 无结果是失败")},
    {QStringLiteral("ZxingBarcodeNode"), QStringLiteral("合成图内无条形码 ⇒ 无结果是失败")},
    {QStringLiteral("TesseractOcrNode"), QStringLiteral("语言数据目录不存在 ⇒ 引擎初始化失败（路径已在 kParamTweaks 里钉死）")},
{QStringLiteral("FeatureSearchNode"), QStringLiteral("空特征库 ⇒ 检索无命中（与识别不到内容同口径判红；入库模式可正常跑）")},
{QStringLiteral("ObjectCountingNode"), QStringLiteral("默认参数没有 YOLO 模型 ⇒ 判红（与 DnnDetect 同口径；配好模型才能跑）")},
    // 特征定位族：默认参数下 templatePath 为空 ⇒ 匹配模式直接判红（原因「匹配模式需要设置模板文件路径」）。
    // ⚠️ 就地更正（U-30／§3.31）：本条归类理由原先写的是"图内无特征可教学 ⇒ 无结果"，那是
    //   trainFromImage 默认 true 时代的口径——每轮从当前图现教，实测 ORB 整图 0 点／中心教学窗 0 点
    //   （SIFT 整图 6 点／教学窗 0 点）⇒ 零对应点判红。默认翻成匹配模式后失败点前移到"没有模板文件"，
    //   判红这件事没变，变的是它停在哪一道。让它"成功"的唯一办法仍是把零结果判成命中 = 静默绿灯。
    //   归类专测见 FeatureMatchTest。
    {QStringLiteral("OpencvFeatureMatchNode"), QStringLiteral("匹配模式无模板文件路径 ⇒ 无结果是失败")},
    // 模板匹配（OpenCV 版）：同一族同一前提。U-30 之前它默认走训练模式、从 ROI 现教现存，
    // 在冒烟里是"喂图就跑成功"的那一类，因此不在本表；默认改成匹配模式后它与上面那条
    // 停在同一道闸上 ⇒ 入本表，反向守卫（unconfiguredResourceNodesFail）继续判它必须红。
    {QStringLiteral("OpencvTemplateMatchNode"), QStringLiteral("匹配模式无模板文件路径 ⇒ 无结果是失败")},
};

// W-2 的专测清单：这八个节点的 process() 走 HalconNode::processDataOutputs() 且**受两道判据约束**。
// 清单与 dataOnlyNode()（端口类型口径）互为正反两面校验：不一致就是"新增了数据节点没进专测"
// 或"某节点的端口类型口径变了"，两种都必须变红。
const QStringList kW2GuardedNodeIds = {
    QStringLiteral("ClassifyNode"), QStringLiteral("CounterNode"), QStringLiteral("FilterNode"),
    QStringLiteral("FormulaNode"), QStringLiteral("FormatNode"), QStringLiteral("ProtocolParseNode"),
    QStringLiteral("RecordNode"), QStringLiteral("SortNode"),
};

// 被端口类型口径**命中但有意豁免**的节点：豁免必须带理由并在这里显式列出，
// 不能靠把判据改弱（例如改成"按类名认"）来解决——那样下一次多收就没人发现了。
// DelayNode：延时的职责是时间门控（循环体/暂停/节拍），`数据输入` 只是可选透传；
//   强制必填后，全量门禁实测 4 个套件 / 14 个测试函数变红（SoakTest 1、NodeGroupTest 2、
//   FlowSnippetTest 1、IntegrationTest 10）；前三个套件已 grep 核实跑的都是纯延时流程。
//   且它空载时不产出任何"参数派生假结果"（run() 明确清空输出）⇒ 与 LoopNode
//   "透传即视为成功（E5）"同族。由 delayStaysGreenOnEmptyLoad 反向钉住，防止豁免被顺手删掉。
// SubFlowNode：process() 是 `return invoke()`（不是 `{ run(); return true; }` 形态），成功与否
//   由子流程自己的执行结果决定；Any 端口是调用接口 ⇒ 留在断言① 的喂图冒烟里。
const QHash<QString, QString> kW2ExemptDataOnlyNodes = {
    {QStringLiteral("DelayNode"), QStringLiteral("时间门控/循环体，空载合法；与 LoopNode 的 E5 透传口径同族")},
    {QStringLiteral("SubFlowNode"), QStringLiteral("成功由子流程执行结果决定，Any 端口是调用接口而非数据输入")},
};

// ---- A5：成功但"全端口零产出"的节点清单（闸的白名单）----
// 由 baseProcessNodesWithDataPortsAreMeasured() 在真实注册表上量出来，不是手抄的猜测。
// SubFlowNode 唯一的零产出路径是 `invoke()` 里"无执行器上下文"那一支（设计期自检：
// src/SubFlowNode.cpp 的 `if (!exec)` ⇒ 清空输出并返回 true）。它和 DelayNode 的 E5
// "透传即视为成功"同族：没有数据可传时，空就是诚实结果，而不是编造出来的假结果。
// 冒烟没有执行器 ⇒ 本条量到的就是这一支；有执行器时的产出契约不在本条口径内
// （要另测，见 SubFlowTest）。
const QHash<QString, QString> kZeroOutputOnSuccessExemptions = {
    {QStringLiteral("SubFlowNode"),
     QStringLiteral("本条只量到设计期无执行器的空转支；有执行器时的产出契约由 SubFlowTest 专测")},
};

// 个别节点需要把参数调到与合成图匹配的值，否则失败是"参数语义"而非"契约"
const QHash<QString, QPair<QString, QVariant>> kParamTweaks = {
    {QStringLiteral("ColorConversionNode"),
     {QStringLiteral("conversionType"), 3 /* GRAY_TO_RGB：输入是单通道灰度图 */}},
    // TesseractOcrNode 的"缺外部资源"前提是**随 cwd 变**的：留空时它按
    // `exe 旁 tessdata/` → 相对路径 `thirdparty/tesseract/tessdata` 兜底
    // （src/TesseractOcrNode.cpp:60~69），从仓库根目录直跑 exe 时兜底路径命中，
    // 于是"没配资源"的节点真的拿到了 eng.traineddata 并认出文本 ⇒ 断言按 ctest
    // 的 cwd（build/）才成立。这里把路径钉死成不存在的目录，两种 cwd 下同一口径。
    {QStringLiteral("TesseractOcrNode"),
     {QStringLiteral("tessdataPath"), QStringLiteral("__vfp_smoke_no_such_tessdata__")}},
};

NodeBase *makeNode(const QString &id, QObject *parent)
{
    NodeBase *node = NodeRegistry::instance().createById(id, parent);
    if (!node)
        return nullptr;
    node->init();   // 端口在 init() 里建立（与 FlowScene::createNode 同一条路径）
    if (kParamTweaks.contains(id)) {
        const auto tweak = kParamTweaks.value(id);
        node->setParam(tweak.first, tweak.second);
    }
    return node;
}

void feedImage(NodeBase *node, const HalconCpp::HImage &himg)
{
    // B2：逻辑槽（图像2/掩膜图像）也吃图——否则图像四则/模板匹配的"第二图"路径永远测不到。
    const int inCount = node->logicalInputPortCount();
    for (int i = 0; i < inCount; ++i) {
        const PortDataType t = (i < node->inputPorts().size())
                                   ? node->inputPorts()[i]->dataType()
                                   : node->inputSlotType(i);
        if (i >= node->inputPorts().size() && t != PortDataType::Image)
            continue;
        auto d = QSharedPointer<DataObject>::create();
        d->setHImage(himg);
        node->setInputData(i, d);
    }
}

bool requiresImage(NodeBase *node)
{
    auto *hn = qobject_cast<HalconNode *>(node);
    return hn && hn->requiresInputImage();
}

// 0 号输出端口是否对外承诺"图像"（HalconNode::init() 默认加的就是 Image 型"输出图像"）
bool port0PromisesImage(NodeBase *node)
{
    const QList<Port *> outs = node->outputPorts();
    return !outs.isEmpty() && outs.first()->dataType() == PortDataType::Image;
}

// 有几路输入是"图像"：断言④ 需要"至少两路图像"才谈得上尺寸不符
int imageInputPortCount(NodeBase *node)
{
    int n = 0;
    for (Port *p : node->inputPorts())
        if (p && p->dataType() == PortDataType::Image)
            ++n;
    // B2：逻辑槽里的图像输入同样算"一路图像"（ImageAdd 的图像2 等）
    for (int i = node->inputPorts().size(); i < node->logicalInputPortCount(); ++i)
        if (node->inputSlotType(i) == PortDataType::Image)
            ++n;
    return n;
}

// W-2 口径：**有输入端口但一路 Image 都没有** ⇒ 纯数据型节点（分类/计数/延时/筛选/格式化/
// 公式/协议解析/记录/排序）。判据取端口类型而非类名清单，新增数据节点会自动进入覆盖面。
// 零输入端口的节点（图像读取、相机源、子流程）不算：它们没有"必填数据输入"可空载。
bool dataOnlyNode(NodeBase *node)
{
    return !node->inputPorts().isEmpty() && imageInputPortCount(node) == 0;
}

// 给数据端口喂一个**类型相符**的值。不能沿用 feedImage：把图像对象连到 Number 端口上，
// DataObject::getData() 仍是无值的（setHImage 不写 m_data），在 W-2 口径里就是空载。
void feedDataInputs(NodeBase *node)
{
    const QList<Port *> ports = node->inputPorts();
    const int logicalCount = node->logicalInputPortCount();
    for (int i = 0; i < logicalCount; ++i) {
        const PortDataType t = (i < ports.size()) ? ports[i]->dataType()
                                                  : node->inputSlotType(i);
        QVariant v;
        DataObject::DataType dt = DataObject::DataType::Number;
        switch (t) {
        case PortDataType::String:
            v = QVariant(QStringLiteral("12,34,56"));
            dt = DataObject::DataType::String;
            break;
        case PortDataType::Array:
            v = QVariant::fromValue(QVector<double>{3.0, 1.0, 2.0});
            dt = DataObject::DataType::Array;
            break;
        case PortDataType::Bool:
            v = QVariant(true);
            dt = DataObject::DataType::Bool;
            break;
        default:   // Number / Any / 其他：给数值
            v = QVariant(42.0);
            break;
        }
        node->setInputData(i, QSharedPointer<DataObject>::create(dt, v));
    }
}

// 成功之后 0 号端口是否真有图像：只判 execute()==true 抓不到"内部清空即返回"的静默绿灯
bool imageOutputEmpty(NodeBase *node)
{
    const QSharedPointer<DataObject> out = node->getOutputData(0);
    return !(out && out->getHImage().IsInitialized());
}

// ---- 产出守卫的直接回归锁（不依赖"恰好有真实节点走到 Clear() 分支"）----

// S-1 的形态本身：run() 只把输出图清掉就返回，从不写 moduleStatus=false
class SilentClearNode : public HalconNode
{
public:
    explicit SilentClearNode(QObject *parent = nullptr) : HalconNode(parent) {}
    void run(bool /*autoSwitch*/) override { m_outputImage.Clear(); }
};

// 基类默认 run() 会透传输入图 ⇒ 守卫不许把它判成失败（防"守卫被写成无条件失败"）
class PassThroughNode : public HalconNode
{
public:
    explicit PassThroughNode(QObject *parent = nullptr) : HalconNode(parent) {}
};

// 豁免通道：确实只产测量值/区域、不透传图像的节点必须还能成功
class MeasureOnlyNode : public HalconNode
{
public:
    explicit MeasureOnlyNode(QObject *parent = nullptr) : HalconNode(parent) {}
    bool requiresImageOutput() const override { return false; }
    void run(bool /*autoSwitch*/) override { m_outputImage.Clear(); }
};

// ---- 数据侧守卫（W-2）的直接回归锁：与上面三条同理，不能依赖"恰好有真实节点走到该分支" ----

// 一个数值进 + 一个数值出，process() 走 helper：两条数据判据各自的本体都要能被单独钉住
class DataProbeBase : public HalconNode
{
public:
    explicit DataProbeBase(QObject *parent = nullptr) : HalconNode(parent) {}
    void init() override
    {
        HalconNode::init();                                        // 0 号图像进/出（本探针不用）
        addInputPort(QStringLiteral("数值输入"), PortDataType::Number);
        addOutputPort(QStringLiteral("数值输出"), PortDataType::Number);
    }
    bool process() override { return processDataOutputs(); }
    void feedNumberInput()
    {
        setInputData(m_inputPorts.size() - 1,
                     QSharedPointer<DataObject>::create(DataObject::DataType::Number, QVariant(7.0)));
    }
    bool dataOutputEmpty() const { return getOutputData(m_outputPorts.size() - 1).isNull(); }

protected:
    void publishNumberOutput()
    {
        setOutputData(m_outputPorts.size() - 1,
                      QSharedPointer<DataObject>::create(DataObject::DataType::Number, QVariant(1.0)));
    }
};

// W-2 修前的形态：吃不到数据也照样"成功"
class DataSilentNode : public DataProbeBase
{
public:
    void run(bool /*autoSwitch*/) override {}
};

class DataProducingNode : public DataProbeBase
{
public:
    void run(bool /*autoSwitch*/) override { publishNumberOutput(); }
};

// 豁免通道：确实只产状态、不产数据的节点必须还能成功
class DataOutputExemptNode : public DataProbeBase
{
public:
    bool requiresDataOutput() const override { return false; }
    void run(bool /*autoSwitch*/) override {}
};

// U-18 闸 C 的写入方探针：本轮判红时把一句原因写进参数表的口径键（lastError），
// 仍不产出数据 ⇒ 交给 processDataOutputs() 的产出守卫判红（与 DataSilentNode 同一红法）。
// ⚠️ 为什么写入方只能由测试扮演：站点清点实测本仓**没有任何数据族算子自写原因字段**
// （ClassifyNode／CounterNode／DelayNode／FilterNode／FormatNode／FormulaNode／
//  ProtocolParseNode／RecordNode／SortNode 九个 .cpp 内 "Note" 与 "lastError" 各 0 处）。
// 这条闸检的是 **"上一轮的口径键不得跨轮存活"**，与谁写无关 ⇒ 将来真有数据族算子开始写原因，它照旧成立。
class DataReasonNode : public DataProbeBase
{
public:
    static QString reasonText() { return QStringLiteral("数值输入无值（上一轮原因）"); }

    void run(bool /*autoSwitch*/) override
    {
        if (m_writeReason)
            setParam(QStringLiteral("lastError"), reasonText());
    }
    bool m_writeReason = true;
};

} // namespace

class NodeExecuteSmokeTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        registerAllNodes();   // 独立测试进程不经过 MainWindow/NodeFactory，注册表需自行填充

        // P1：反向守卫 dataNodesSucceedWithTypedInput 会把「数据记录」算子真跑一轮，它要写库。
        // 本进程不经过 main() 的 initialize()，那条写会落在**从未初始化**的连接上
        // （即 2026-10-09 现场日志里 "Parameter count mismatch" 的成因），修完之后它会判红。
        // 所以这里给一条临时库：既让"写成功"是真的，也与生产 data/visionflow.db 隔离。
        QVERIFY2(m_dbDir.isValid(), "无法创建冒烟测试的数据库临时目录");
        QVERIFY2(AppDatabase::instance()->initialize(
                     m_dbDir.filePath(QStringLiteral("smoke.db"))),
                 qPrintable(QStringLiteral("冒烟测试数据库初始化失败: %1")
                            .arg(AppDatabase::instance()->lastDatabaseError())));
    }

    void registryIsNotEmpty()
    {
        // 空表必须红：否则"零节点冒烟"会静默通过（本用例要抓的正是这类假绿）
        const int n = NodeRegistry::instance().all().size();
        QVERIFY2(n > 60, qPrintable(QStringLiteral("注册表规模异常：%1").arg(n)));
    }

    void defaultParamsWithImageSucceed()
    {
        const HalconCpp::HImage himg = OpencvUtil::matToHimage(makePart());
        const QList<NodeRegistration> regs = NodeRegistry::instance().all();

        // eligible 由注册表直接算出（不进循环），才能校验"确有节点被静默漏掉"这一维
        int skipped = 0;
        for (const NodeRegistration &reg : regs) {
            if (kNeedsDeviceOrIo.contains(reg.id) || kFailsWithoutResource.contains(reg.id))
                ++skipped;
        }
        const int eligible = regs.size() - skipped;

        QStringList failures;
        QStringList emptyOutput;   // S-1：判成功但零产出（下游只会看到"缺输入图像"，掩盖真因）
        QStringList notCreated;
        QStringList dataOnly;      // W-2：没有 Image 输入端口的纯数据节点，本条喂图无从判定
        int executed = 0;

        for (const NodeRegistration &reg : regs) {
            if (kNeedsDeviceOrIo.contains(reg.id) || kFailsWithoutResource.contains(reg.id))
                continue;
            NodeBase *node = makeNode(reg.id, this);
            if (!node) {
                notCreated << reg.id;
                continue;
            }
            // 数据型节点的输入是数值/字符串/数组，喂一张图等于什么都没喂（见 dataOnlyNode 注释）
            // ⇒ 不进本条，由 dataNodesFailOnEmptyLoad / dataNodesSucceedWithTypedInput 专测。
            if (dataOnlyNode(node) && !kW2ExemptDataOnlyNodes.contains(reg.id)) {
                dataOnly << reg.id;
                delete node;
                continue;
            }
            feedImage(node, himg);
            ++executed;
            const bool ok = node->execute();
            if (!ok)
                failures << reg.id;
            else if (port0PromisesImage(node) && imageOutputEmpty(node))
                emptyOutput << reg.id;
            delete node;
        }
        QVERIFY2(failures.isEmpty(),
                 qPrintable(QStringLiteral("以下算子默认参数 + 有效图像仍被判失败：") + failures.join(QStringLiteral(", "))));
        QVERIFY2(emptyOutput.isEmpty(),
                 qPrintable(QStringLiteral("以下算子判成功但 0 号图像输出端口为空（静默绿灯）：")
                            + emptyOutput.join(QStringLiteral(", "))));
        // W-2 覆盖面自洽：分流出去的必须正是"受 W-2 约束的那八个"。多出来=新增数据节点没进专测；
        // 少了=某节点加了图像端口或改了类型，两条专测的覆盖面正在缩水。
        // （DelayNode / SubFlowNode 也命中端口类型口径，但在这里显式豁免 ⇒ 不进 dataOnly 分流，
        //  仍按原样喂图；豁免理由见 kW2ExemptDataOnlyNodes。）
        QStringList actualDataOnly = dataOnly;
        QStringList expectedDataOnly = kW2GuardedNodeIds;
        actualDataOnly.sort();
        expectedDataOnly.sort();
        QVERIFY2(actualDataOnly == expectedDataOnly,
                 qPrintable(QStringLiteral("数据型节点口径与 W-2 专测清单不一致：实际 [")
                            + actualDataOnly.join(QStringLiteral(", ")) + QStringLiteral("] 期望 [")
                            + expectedDataOnly.join(QStringLiteral(", ")) + QStringLiteral("]")));
        // 覆盖面数字随门禁一起打印：文档里引用的这几个数必须能由同一条 ctest 日志复现
        qDebug().noquote() << QStringLiteral("W2-SCOPE regs=%1 eligible=%2 dataOnly=%3 executed=%4 exempt=%5")
                                  .arg(regs.size()).arg(eligible).arg(dataOnly.size())
                                  .arg(executed).arg(kW2ExemptDataOnlyNodes.size());
        // 覆盖面断言放在实质结论之后：软下限写错时不得掩盖上面的真实命中
        QVERIFY2(notCreated.isEmpty(),
                 qPrintable(QStringLiteral("注册表条目创建失败：") + notCreated.join(QStringLiteral(", "))));
        QVERIFY2(executed == eligible - dataOnly.size(),
                 qPrintable(QStringLiteral("受检数 %1 ≠ 应检数 %2（有注册节点未进入冒烟）")
                            .arg(executed).arg(eligible - dataOnly.size())));
        // 软下限只用来抓"覆盖面塌了"：本轮实测 45（53 应检 − 8 个 W-2 数据型分流），留 5 的余量
        QVERIFY2(eligible - dataOnly.size() >= 40, qPrintable(QStringLiteral("覆盖面过小：%1").arg(eligible)));
    }

    // 产出守卫本体（S-1 的直接回归锁）：三种形态各自钉死。遍历式断言只能覆盖"恰好有真实
    // 节点走到 Clear() 分支"的那些情形，守卫本身被删掉/改成无条件都会漏过去。
    void outputGuardShapesBehaveAsContracted()
    {
        const HalconCpp::HImage himg = OpencvUtil::matToHimage(makePart());

        SilentClearNode silent;          // 不传 parent：栈对象由作用域销毁
        silent.init();
        feedImage(&silent, himg);
        QVERIFY2(!silent.execute(),
                 "run() 只 Clear() 就返回 ⇒ 必须判失败（这正是 S-1 的静默绿灯形态）");
        QVERIFY(!silent.getParam(QStringLiteral("moduleStatus")).toBool());
        QVERIFY(imageOutputEmpty(&silent));

        PassThroughNode passThrough;
        passThrough.init();
        feedImage(&passThrough, himg);
        QVERIFY2(passThrough.execute(), "基类默认透传有产出 ⇒ 守卫不得把它判成失败");
        QVERIFY(!imageOutputEmpty(&passThrough));

        MeasureOnlyNode measureOnly;
        measureOnly.init();
        feedImage(&measureOnly, himg);
        QVERIFY2(measureOnly.execute(),
                 "覆写 requiresImageOutput()=false 的节点必须仍可成功（豁免通道不能失效）");
    }

    // W-2 数据侧守卫本体：三条判据各自钉死，不依赖注册表里"恰好有节点走到该分支"。
    void dataGuardShapesBehaveAsContracted()
    {
        {   // 空载守卫：必填数据端口没有值 ⇒ 失败 + 写位 + 清输出
            DataProducingNode n;
            n.init();
            QVERIFY2(!n.execute(), "引用了必填数据输入却没接线 ⇒ 必须判失败");
            QVERIFY(!n.getParam(QStringLiteral("moduleStatus")).toBool());
            QVERIFY(n.dataOutputEmpty());
        }
        {   // 产出守卫：有有效输入，但 run() 什么都不产 ⇒ 仍是失败（W-2 修前的静默绿灯形态）
            DataSilentNode n;
            n.init();
            n.feedNumberInput();
            QVERIFY2(!n.execute(),
                     "有效输入 + run() 零产出 ⇒ 必须判失败（数据侧的 S-1 形态）");
            QVERIFY(!n.getParam(QStringLiteral("moduleStatus")).toBool());
        }
        {   // 反向：正常产出的节点两种情况都要绿
            DataProducingNode n;
            n.init();
            n.feedNumberInput();
            QVERIFY2(n.execute(), "有必填输入且有产出 ⇒ 守卫不得把它判成失败");
            QVERIFY(n.getParam(QStringLiteral("moduleStatus")).toBool());
            QVERIFY(!n.dataOutputEmpty());
        }
        {   // 豁免通道：免掉产出判据后必须仍能成功，但必填判据不受豁免影响
            DataOutputExemptNode n;
            n.init();
            n.feedNumberInput();
            QVERIFY2(n.execute(),
                     "覆写 requiresDataOutput()=false 的节点必须仍可成功（豁免通道不能失效）");
            DataOutputExemptNode m;
            m.init();
            QVERIFY2(!m.execute(),
                     "豁免的是产出判据，不是必填判据：空载仍须失败");
        }
    }

    // U-18 闸 C：数据族侧「上一轮的原因不得跨轮存活」——processDataOutputs() 每轮开始作废
    void dataReasonFieldDoesNotReplayAcrossRounds()
    {
        DataReasonNode n;
        n.init();
        n.feedNumberInput();

        // 前提：第一轮写下原因 ⇒ 判红后必须读得到。少了这条，下面的"作废"断言会在空集上假绿
        QVERIFY2(!n.execute(), "探针本轮零产出 ⇒ 必须判红");
        QVERIFY2(n.getParam(QStringLiteral("lastError")).toString() == DataReasonNode::reasonText(),
                 qPrintable(QStringLiteral("前提破坏：本轮写下的原因没有留在参数表，读到=\"")
                            + n.getParam(QStringLiteral("lastError")).toString()
                            + QStringLiteral("\"")));

        // 闸：第二轮不再写原因（基类守卫那几条就是这种形态）⇒ 上一轮的原因必须已经作废，
        // 不能被当成"本轮原因"发布给结果表
        n.m_writeReason = false;
        QVERIFY2(!n.execute(), "第二轮同样零产出 ⇒ 仍须判红");
        QVERIFY2(n.getParam(QStringLiteral("lastError")).toString().isEmpty(),
                 qPrintable(QStringLiteral("上一轮原因跨轮存活，会被当成本轮原因发布：\"")
                            + n.getParam(QStringLiteral("lastError")).toString()
                            + QStringLiteral("\"")));
    }

    // W-3：跳过清单一旦因算子改名/注销而失配，该节点会静默退出覆盖面而不是变红
    void skipListsMatchRegistry()
    {
        const QList<NodeRegistration> regs = NodeRegistry::instance().all();
        QSet<QString> ids;
        for (const NodeRegistration &r : regs)
            ids.insert(r.id);

        QStringList stale;
        for (auto it = kNeedsDeviceOrIo.constBegin(); it != kNeedsDeviceOrIo.constEnd(); ++it)
            if (!ids.contains(it.key()))
                stale << it.key();
        for (auto it = kFailsWithoutResource.constBegin(); it != kFailsWithoutResource.constEnd(); ++it)
            if (!ids.contains(it.key()))
                stale << it.key();
        for (auto it = kW2ExemptDataOnlyNodes.constBegin(); it != kW2ExemptDataOnlyNodes.constEnd(); ++it)
            if (!ids.contains(it.key()))
                stale << it.key();
        QStringList missingW2;
        for (const QString &id : kW2GuardedNodeIds)
            if (!ids.contains(id))
                missingW2 << id;
        QVERIFY2(missingW2.isEmpty(),
                 qPrintable(QStringLiteral("W-2 专测清单里有已改名/已注销的 id：")
                            + missingW2.join(QStringLiteral(", "))));
        QVERIFY2(stale.isEmpty(),
                 qPrintable(QStringLiteral("跳过清单里有已改名/已注销的 id（覆盖面正在悄悄缩水）：")
                            + stale.join(QStringLiteral(", "))));

        // 排除表必须全部命中注册表条目，且总数与注册规模自洽
        int skippedInRegistry = 0;
        for (const QString &id : ids)
            if (kNeedsDeviceOrIo.contains(id) || kFailsWithoutResource.contains(id))
                ++skippedInRegistry;
        QVERIFY2(regs.size() - skippedInRegistry >= 50,
                 qPrintable(QStringLiteral("可冒烟规模异常：%1 - %2").arg(regs.size()).arg(skippedInRegistry)));
    }

    // S-1：两路图像尺寸不符会走到 run() 里"只 Clear() 就 return"的分支。这些分支从不写
    // moduleStatus=false ⇒ 契约翻转后判成功但零产出，下游只会看到"缺输入图像"，掩盖真因。
    // 入选口径（N-A 收紧）：**Image 型输入端口 ≥ 2** 的节点。只看"输入端口数 ≥2"会把纯数据型
    // 多输入节点也算进来——给它的数据端口喂一张 32×32 图并不构成有意义的"尺寸不符"，虚增分母。
    void mismatchedImageSizesNeverGreen()
    {
        const HalconCpp::HImage big = OpencvUtil::matToHimage(makePart(64, 64));
        const HalconCpp::HImage small = OpencvUtil::matToHimage(makePart(32, 32));
        QStringList greenWithNoOutput;
        QStringList notCreated;
        int eligible = 0, executed = 0;

        const QList<NodeRegistration> regs = NodeRegistry::instance().all();
        for (const NodeRegistration &reg : regs) {
            if (kNeedsDeviceOrIo.contains(reg.id) || kFailsWithoutResource.contains(reg.id))
                continue;
            NodeBase *node = makeNode(reg.id, this);
            if (!node) {
                notCreated << reg.id;
                continue;
            }
            if (imageInputPortCount(node) < 2) {
                delete node;         // 凑不出"两路图像"，这条分支走不到
                continue;
            }
            ++eligible;
            const int inCount = node->inputPorts().size();
            for (int i = 0; i < inCount; ++i) {
                auto d = QSharedPointer<DataObject>::create();
                d->setHImage(i == 0 ? big : small);
                node->setInputData(i, d);
            }
            ++executed;
            const bool ok = node->execute();
            if (ok && port0PromisesImage(node) && imageOutputEmpty(node))
                greenWithNoOutput << reg.id;
            delete node;
        }
        // 实质结论先断言：覆盖面数字的写法错了也不能把真实命中盖住（本轮就发生过一次）
        QVERIFY2(greenWithNoOutput.isEmpty(),
                 qPrintable(QStringLiteral("尺寸不符时判成功却零产出（静默绿灯）：")
                            + greenWithNoOutput.join(QStringLiteral(", "))));
        QVERIFY2(executed == eligible,
                 qPrintable(QStringLiteral("受检数 %1 ≠ 合格数 %2（有节点被静默跳过）").arg(executed).arg(eligible)));
        QVERIFY2(notCreated.isEmpty(),
                 qPrintable(QStringLiteral("注册表条目创建失败：") + notCreated.join(QStringLiteral(", "))));
        // 下限取本轮实测值 2（口径收紧后只有 ImageSub / ImageDiv 有两个 Image 输入端口）。
        // 这条不再是要害：守卫本体已由 outputGuardShapesBehaveAsContracted 用探针直接钉住，
        // 此处只保证"真实双路图像节点"这条覆盖面不塌。
        QVERIFY2(eligible >= 2, qPrintable(QStringLiteral("双路图像输入节点口径塌了：%1").arg(eligible)));
    }

    void imageInputNodesRejectMissingImage()
    {
        QStringList wronglySucceeded;
        int checked = 0;
        const QList<NodeRegistration> regs = NodeRegistry::instance().all();
        for (const NodeRegistration &reg : regs) {
            if (kNeedsDeviceOrIo.contains(reg.id))
                continue;
            NodeBase *node = makeNode(reg.id, this);
            if (!node)
                continue;
            if (!requiresImage(node)) {
                delete node;   // 不要求图像的节点（公式/计数/条件判定/协议解析等）不在本条口径内
                continue;
            }
            ++checked;
            if (node->execute())
                wronglySucceeded << reg.id;
            delete node;
        }
        // 实质结论先断言：覆盖面下限写错时不能把真实命中盖住
        QVERIFY2(wronglySucceeded.isEmpty(),
                 qPrintable(QStringLiteral("以下算子没有任何输入图像却判成功：") + wronglySucceeded.join(QStringLiteral(", "))));
        QVERIFY2(checked >= 40, qPrintable(QStringLiteral("覆盖面过小：%1").arg(checked)));
    }

    // ---- W-2：数据端口的必填/产出契约（空载不得绿灯）----
    // 这九个数据节点的 process() 原本都是 `run(); return true;` ⇒ 空载时 run() 各自吐出
    // "参数派生的常量"（分类恒为「中」、筛选恒为 false、格式化恒为模板、记录恒写一行空值），
    // 一条从没接线的流程也能整条绿到底。现在其中八个受契约约束，DelayNode 显式豁免（理由见
    // kW2ExemptDataOnlyNodes）。这里钉四件事：
    //   ① 空载必红（且 moduleStatus=false、输出全清）
    //   ② 带类型相符的输入必绿（反向守卫：契约不能写成"无条件失败"）
    //   ③ FormulaNode 的必填集随表达式引用逐端口变化（p0~p3 是可选操作数，不是全必填）
    //   ④ 豁免节点空载仍绿（防止豁免被顺手删掉，也防止判据被改成无条件失败）
    void dataNodesFailOnEmptyLoad()
    {
        QStringList wronglySucceeded;
        QStringList statusNotFalse;
        QStringList staleOutput;
        int checked = 0;
        for (const QString &id : kW2GuardedNodeIds) {
            NodeBase *node = makeNode(id, this);
            QVERIFY2(node != nullptr, qPrintable(id));
            ++checked;
            if (node->execute())
                wronglySucceeded << id;   // 一个输入都不喂 ⇒ 必须失败
            if (node->getParam(QStringLiteral("moduleStatus")).toBool())
                statusNotFalse << id;     // 红灯要能在参数表上看到，不能只体现在返回值
            for (int p = 0; p < node->outputPorts().size(); ++p)
                if (node->getOutputData(p))
                    staleOutput << QStringLiteral("%1#%2").arg(id).arg(p);
            delete node;
        }
        QVERIFY2(wronglySucceeded.isEmpty(),
                 qPrintable(QStringLiteral("数据型节点空载仍判成功（静默绿灯）：")
                            + wronglySucceeded.join(QStringLiteral(", "))));
        QVERIFY2(statusNotFalse.isEmpty(),
                 qPrintable(QStringLiteral("数据型节点空载却未写 moduleStatus=false：")
                            + statusNotFalse.join(QStringLiteral(", "))));
        QVERIFY2(staleOutput.isEmpty(),
                 qPrintable(QStringLiteral("失败轮仍留有输出（下游会读到上一轮结果）：")
                            + staleOutput.join(QStringLiteral(", "))));
        QVERIFY2(checked == kW2GuardedNodeIds.size(),
                 qPrintable(QStringLiteral("覆盖面缩水：%1/%2").arg(checked).arg(kW2GuardedNodeIds.size())));
    }

    void protocolParseRejectsMissingOrNonNumericFields()
    {
        const auto makeFields = [](const QString &type, int index) {
            return QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("value")},
                                             {QStringLiteral("type"), type},
                                             {QStringLiteral("index"), index}}};
        };
        const auto feed = [](ProtocolParseNode &node, const QString &text) {
            node.setInputData(0, QSharedPointer<DataObject>::create(
                DataObject::DataType::String, QVariant(text)));
        };

        {
            ProtocolParseNode node;
            node.init();
            node.setParam(QStringLiteral("fieldDefs"), makeFields(QStringLiteral("int"), 0));
            feed(node, QStringLiteral("12"));
            QVERIFY2(node.execute(), "合法 int 字段必须继续成功");
            const auto output = node.getOutputData(0);
            QVERIFY(output);
            const QJsonObject json = QJsonDocument::fromJson(output->getData().toString().toUtf8()).object();
            QCOMPARE(json.value(QStringLiteral("value")).toInt(), 12);
        }
        {
            ProtocolParseNode node;
            node.init();
            node.setParam(QStringLiteral("fieldDefs"), makeFields(QStringLiteral("float"), 0));
            feed(node, QStringLiteral("not-a-number"));
            QVERIFY2(!node.execute(), "float 文本不可解析时不得输出 0.0 并判成功");
            QVERIFY(!node.getParam(QStringLiteral("moduleStatus")).toBool());
            QVERIFY(!node.getParam(QStringLiteral("lastError")).toString().isEmpty());
            QVERIFY(!node.getOutputData(0));
        }
        {
            ProtocolParseNode node;
            node.init();
            node.setParam(QStringLiteral("fieldDefs"), makeFields(QStringLiteral("int"), 2));
            feed(node, QStringLiteral("12,34"));
            QVERIFY2(!node.execute(), "字段索引越界时不得补 0 并判成功");
            QVERIFY(!node.getOutputData(0));
        }
        {
            const QVariantList fields{
                QVariantMap{{QStringLiteral("name"), QStringLiteral("n")},
                            {QStringLiteral("type"), QStringLiteral("int")},
                            {QStringLiteral("index"), 0}},
                QVariantMap{{QStringLiteral("name"), QStringLiteral("text")},
                            {QStringLiteral("type"), QStringLiteral("string")},
                            {QStringLiteral("index"), 1}}};
            ProtocolParseNode node;
            node.init();
            node.setParam(QStringLiteral("delimiter"), QStringLiteral(";"));
            node.setParam(QStringLiteral("fieldDefs"), fields);
            feed(node, QStringLiteral("7;OK"));
            QVERIFY2(node.execute(), "正常 int+string 组合必须继续成功");
            const auto output = node.getOutputData(0);
            QVERIFY(output);
            const QJsonObject json = QJsonDocument::fromJson(output->getData().toString().toUtf8()).object();
            QCOMPARE(json.value(QStringLiteral("n")).toInt(), 7);
            QCOMPARE(json.value(QStringLiteral("text")).toString(), QStringLiteral("OK"));

            // 同一配置下，int 字段坏值不得被跳过之后仍发布正常 string 字段。
            feed(node, QStringLiteral("bad;OK"));
            QVERIFY2(!node.execute(), "任一已声明字段失败时整轮必须失败");
            QVERIFY(!node.getOutputData(0));
            QVERIFY(node.getParam(QStringLiteral("lastError")).toString().contains(
                QStringLiteral("整数字段")));

            // 直接 run()（同一节点、同一配置）失败→成功必须自行恢复状态并作废旧原因
            feed(node, QStringLiteral("7;OK"));
            node.run();
            QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
                     "协议解析 直接 run 失败→成功后 moduleStatus 必须恢复 true");
            QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
                     "协议解析 直接 run 成功轮不得残留上一轮原因");
            QVERIFY(node.getOutputData(0));
            // 直接 run() 成功→失败也必须清掉上一轮输出
            feed(node, QStringLiteral("bad;OK"));
            node.run();
            QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
                     "协议解析 直接 run 坏字段必须判红");
            QVERIFY2(!node.getOutputData(0),
                     "协议解析 直接 run 失败轮不得残留上一轮解析结果");
            feed(node, QStringLiteral("7;OK"));
            node.run();
            QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool()
                         && node.getOutputData(0)
                         && node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
                     "协议解析 直接 run 失败→成功未恢复输出/状态或残留原因");
        }
    }

    void protocolParseRejectsDuplicateFieldNames()
    {
        ProtocolParseNode node;
        node.init();
        node.setParam(QStringLiteral("fieldDefs"), QVariantList{
            QVariantMap{{QStringLiteral("name"), QStringLiteral("x")},
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("index"), 0}},
            QVariantMap{{QStringLiteral("name"), QStringLiteral("x")},
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("index"), 1}}});
        node.setInputData(0, QSharedPointer<DataObject>::create(
            DataObject::DataType::String, QVariant(QStringLiteral("first,second"))));

        QVERIFY2(!node.execute(), "重复 JSON 字段名会静默覆盖前一项，必须拒绝");
        QVERIFY(!node.getOutputData(0));
        QVERIFY(node.getParam(QStringLiteral("lastError")).toString().contains(
            QStringLiteral("重复")));
    }

    void protocolParseRejectsEmptyFieldDefinitions()
    {
        ProtocolParseNode node;
        node.init();
        node.setParam(QStringLiteral("fieldDefs"), QVariantList{});
        node.setInputData(0, QSharedPointer<DataObject>::create(
            DataObject::DataType::String, QVariant(QStringLiteral("12"))));

        QVERIFY2(!node.execute(), "零字段不应输出空 JSON 对象并判成功");
        QVERIFY(!node.getOutputData(0));
        QVERIFY(node.getParam(QStringLiteral("lastError")).toString().contains(
            QStringLiteral("至少需要一个字段")));
    }

    void protocolParseRejectsEmptyDelimiter()
    {
        ProtocolParseNode node;
        node.init();
        node.setParam(QStringLiteral("delimiter"), QString());
        node.setParam(QStringLiteral("fieldDefs"), QVariantList{
            QVariantMap{{QStringLiteral("name"), QStringLiteral("text")},
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("index"), 0}}});
        node.setInputData(0, QSharedPointer<DataObject>::create(
            DataObject::DataType::String, QVariant(QStringLiteral("ABC"))));

        QVERIFY2(!node.execute(), "空分隔符不能靠 QString::split 的隐式行为继续解析");
        QVERIFY(!node.getOutputData(0));
        QVERIFY(node.getParam(QStringLiteral("lastError")).toString().contains(
            QStringLiteral("分隔符不能为空")));
    }

    void protocolParseRejectsMalformedFieldIndexes()
    {
        const QList<QVariant> badIndexes{
            QVariant(QStringLiteral("abc")), QVariant(-1), QVariant(1.5), QVariant()};
        QStringList problems;
        for (const QVariant &badIndex : badIndexes) {
            ProtocolParseNode node;
            node.init();
            node.setParam(QStringLiteral("fieldDefs"), QVariantList{
                QVariantMap{{QStringLiteral("name"), QStringLiteral("text")},
                            {QStringLiteral("type"), QStringLiteral("string")},
                            {QStringLiteral("index"), badIndex}}});
            node.setInputData(0, QSharedPointer<DataObject>::create(
                DataObject::DataType::String, QVariant(QStringLiteral("first,second"))));

            if (node.execute())
                problems << QStringLiteral("index=%1 was accepted").arg(badIndex.toString());
            if (node.getOutputData(0))
                problems << QStringLiteral("index=%1 published output").arg(badIndex.toString());
            if (node.getParam(QStringLiteral("moduleStatus")).toBool())
                problems << QStringLiteral("index=%1 did not clear moduleStatus").arg(badIndex.toString());
            if (!node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("索引")))
                problems << QStringLiteral("index=%1 missed explicit index error").arg(badIndex.toString());
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QStringLiteral("; "))));

        // 合法字符串索引是旧表格常见的存储形态，执行时必须能明确解析为整数。
        ProtocolParseNode numericText;
        numericText.init();
        numericText.setParam(QStringLiteral("fieldDefs"), QVariantList{
            QVariantMap{{QStringLiteral("name"), QStringLiteral("text")},
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("index"), QStringLiteral("1")}}});
        numericText.setInputData(0, QSharedPointer<DataObject>::create(
            DataObject::DataType::String, QVariant(QStringLiteral("first,second"))));
        QVERIFY(numericText.execute());
        QCOMPARE(numericText.getOutputData(0)->getData().toString(),
                 QStringLiteral("{\"text\":\"second\"}"));

        // 同一实例先发布成功结果，再改成坏配置：失败轮不得保留上一轮 JSON。
        QVERIFY(numericText.getOutputData(0));
        numericText.setParam(QStringLiteral("fieldDefs"), QVariantList{
            QVariantMap{{QStringLiteral("name"), QStringLiteral("text")},
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("index"), QStringLiteral("bad")}}});
        QVERIFY(!numericText.execute());
        QVERIFY(!numericText.getOutputData(0));
    }

    void protocolParsePanelDoesNotSilentlyRewriteInvalidConfiguration()
    {
        ProtocolParseNode node;
        node.init();
        QWidget *panel = node.createParamPanel();
        QVERIFY(panel);
        auto *table = panel->findChild<QTableWidget *>(QStringLiteral("fieldDefs"));
        QVERIFY(table);
        QPushButton *applyButton = nullptr;
        for (QPushButton *button : panel->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("应用")) {
                applyButton = button;
                break;
            }
        }
        QVERIFY(applyButton);

        QStringList problems;
        table->item(0, 2)->setText(QStringLiteral("unapplied"));
        node.updateParamPanel(panel);
        if (table->item(0, 2)->text() != QStringLiteral("unapplied"))
            problems << QStringLiteral("execution refresh discarded unapplied table edit");
        table->item(0, 2)->setText(QStringLiteral("abc"));
        applyButton->click();
        const QVariantList fields = node.getParam(QStringLiteral("fieldDefs")).toList();
        const QVariant storedIndex = fields.isEmpty()
            ? QVariant() : fields.first().toMap().value(QStringLiteral("index"));
        if (storedIndex.toString() != QStringLiteral("abc")) {
            problems << QStringLiteral("invalid index was rewritten to %1")
                            .arg(storedIndex.toString());
        }
        auto *status = panel->findChild<QLabel *>(QStringLiteral("parseConfigStatus"));
        if (!status) {
            problems << QStringLiteral("missing parseConfigStatus label");
        } else if (!status->text().contains(QStringLiteral("索引"))) {
            problems << QStringLiteral("panel did not show index error: %1").arg(status->text());
        }

        table->setRowCount(0);
        applyButton->click();
        if (!node.getParam(QStringLiteral("fieldDefs")).toList().isEmpty())
            problems << QStringLiteral("empty table was replaced by a default field");
        if (status && !status->text().contains(QStringLiteral("至少需要一个字段"))) {
            problems << QStringLiteral("panel did not show empty-field error: %1")
                            .arg(status->text());
        }

        // 外部加载/取消回滚改变参数表后，即使表格正在显示错误也必须重建。
        QVariantList restored;
        restored.append(QVariantMap{{QStringLiteral("name"), QStringLiteral("restored")},
                                    {QStringLiteral("type"), QStringLiteral("string")},
                                    {QStringLiteral("index"), 0}});
        node.setParam(QStringLiteral("fieldDefs"), restored);
        node.updateParamPanel(panel);
        if (table->rowCount() != 1 || table->item(0, 0)->text() != QStringLiteral("restored"))
            problems << QStringLiteral("external fieldDefs change did not refresh table");

        auto *delimiter = panel->findChild<QLineEdit *>(QStringLiteral("delimiter"));
        if (!delimiter) {
            problems << QStringLiteral("missing delimiter editor");
        } else {
            delimiter->setText(QString());
            QMetaObject::invokeMethod(delimiter, "editingFinished");
            if (!node.getParam(QStringLiteral("delimiter")).toString().isEmpty())
                problems << QStringLiteral("empty delimiter was silently restored to comma");
            if (status && !status->text().contains(QStringLiteral("分隔符不能为空")))
                problems << QStringLiteral("panel did not show empty-delimiter error");
        }

        delete panel;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QStringLiteral("; "))));
    }

    // fieldDefs 是声明式列表参数（ParamType::VariantList）：用户点“应用”改配置时必须推进
    // configurationRevision，否则轮次快照的 configurationVersion 不变化，旧结果
    // 会被当成当前配置的结果。运行期结果/状态写回仍不得推进。
    void protocolParseFieldDefsEditsAdvanceConfigurationRevision()
    {
        ProtocolParseNode node;
        node.init();
        // fieldDefs 必须是声明式列表参数：归一化、配置版本与帮助描述都走同一条契约，
        // 不能再靠 ProtocolParseNode 的专用 setParam 分支冒充“配置”。
        const ParamSpec *fieldSpec = nullptr;
        for (const ParamSpec &spec : node.paramSpecs()) {
            if (spec.name == QStringLiteral("fieldDefs")) {
                fieldSpec = &spec;
                break;
            }
        }
        QVERIFY(fieldSpec);
        QCOMPARE(fieldSpec->type, ParamType::VariantList);
        const QVariantList defaultDefs = node.getParam(QStringLiteral("fieldDefs")).toList();
        QVERIFY(!defaultDefs.isEmpty());

        const auto core = node.paramCore();
        const quint64 start = ThreadSafeParams::configurationRevision(core);

        QWidget *panel = node.createParamPanel();
        QVERIFY(panel);
        auto *table = panel->findChild<QTableWidget *>(QStringLiteral("fieldDefs"));
        QVERIFY(table);
        QPushButton *applyButton = nullptr;
        for (QPushButton *button : panel->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("应用")) {
                applyButton = button;
                break;
            }
        }
        QVERIFY(applyButton);
        QVERIFY(table->item(0, 2));

        // 面板应用：索引 0 → 1，值变化 ⇒ 恰好推进一次。
        table->item(0, 2)->setText(QStringLiteral("1"));
        applyButton->click();
        const quint64 afterApply = ThreadSafeParams::configurationRevision(core);
        QCOMPARE(afterApply, start + 1);

        // 同值再次应用：不得重复推进。
        applyButton->click();
        QCOMPARE(ThreadSafeParams::configurationRevision(core), afterApply);

        // 非法索引必须原值进入参数表（不能静默变 0/行号），由执行期共享校验拒绝。
        table->item(0, 2)->setText(QStringLiteral("abc"));
        applyButton->click();
        const quint64 afterInvalidIndex = ThreadSafeParams::configurationRevision(core);
        QCOMPARE(afterInvalidIndex, afterApply + 1);
        const QVariantList invalidDefs = node.getParam(QStringLiteral("fieldDefs")).toList();
        QCOMPARE(invalidDefs.size(), 1);
        QCOMPARE(invalidDefs.first().toMap().value(QStringLiteral("index")).toString(),
                 QStringLiteral("abc"));
        node.setParam(QStringLiteral("fieldDefs"), invalidDefs);   // 同值：不推进
        QCOMPARE(ThreadSafeParams::configurationRevision(core), afterInvalidIndex);

        // 程序化配置写入走同一口径。
        QVariantList renamed = node.getParam(QStringLiteral("fieldDefs")).toList();
        QVERIFY(!renamed.isEmpty());
        QVariantMap first = renamed.first().toMap();
        first.insert(QStringLiteral("name"), QStringLiteral("changed"));
        renamed[0] = first;
        node.setParam(QStringLiteral("fieldDefs"), renamed);
        const quint64 afterProgrammatic = ThreadSafeParams::configurationRevision(core);
        QCOMPARE(afterProgrammatic, afterInvalidIndex + 1);

        // 运行期结果/状态写回仍不得推进配置版本。
        node.setParam(QStringLiteral("lastError"), QStringLiteral("runtime-only"));
        QCOMPARE(ThreadSafeParams::configurationRevision(core), afterProgrammatic);

        // 非列表值回退到声明的默认列表（不是把字符串原样塞进参数表）。
        node.setParam(QStringLiteral("fieldDefs"), QStringLiteral("not-a-list"));
        QCOMPARE(ThreadSafeParams::configurationRevision(core), afterProgrammatic + 1);
        const QVariantList fallbackDefs = node.getParam(QStringLiteral("fieldDefs")).toList();
        QCOMPARE(fallbackDefs.size(), defaultDefs.size());
        QCOMPARE(fallbackDefs.first().toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("Field_0"));

        delete panel;
    }

    void dataNodesSucceedWithTypedInput()
    {
        QStringList failed;
        QStringList statusNotTrue;
        QStringList noOutput;
        for (const QString &id : kW2GuardedNodeIds) {
            NodeBase *node = makeNode(id, this);
            QVERIFY2(node != nullptr, qPrintable(id));
            feedDataInputs(node);       // 每个输入端口给一个类型相符的值
            if (!node->execute())
                failed << id;
            else if (!node->getParam(QStringLiteral("moduleStatus")).toBool())
                statusNotTrue << id;
            bool produced = false;
            for (int p = 0; p < node->outputPorts().size(); ++p)
                produced = produced || bool(node->getOutputData(p));
            if (!produced)
                noOutput << id;
            delete node;
        }
        // 反向守卫：契约不能写成"无条件失败"，否则空载断言只是恰好和真失败撞在一起
        QVERIFY2(failed.isEmpty(),
                 qPrintable(QStringLiteral("数据型节点有有效输入却判失败：") + failed.join(QStringLiteral(", "))));
        QVERIFY2(statusNotTrue.isEmpty(),
                 qPrintable(QStringLiteral("数据型节点成功却未置 moduleStatus=true：")
                            + statusNotTrue.join(QStringLiteral(", "))));
        QVERIFY2(noOutput.isEmpty(),
                 qPrintable(QStringLiteral("数据型节点成功却零产出：") + noOutput.join(QStringLiteral(", "))));
    }

    // P1 的正向半边：「数据记录」的绿灯必须等于"这一行真的进了库"。
    // 上面三条守卫都抓不到反方向的问题——若有人把写库整段删掉，空载仍红、有输入仍绿、
    // 输出仍有值，检测结果却一条都不落库。本条用 queryResults 回读把"绿"钉在库上。
    void recordNodeGreenMeansRowActuallyStored()
    {
        const QString flow = QStringLiteral("smokeRecordFlow");
        RecordNode node;
        node.init();
        node.setParam(QStringLiteral("flowName"), flow);
        node.setParam(QStringLiteral("nodeName"), QStringLiteral("smokeRecordNode"));
        node.setInputData(0, QSharedPointer<DataObject>::create(DataObject::DataType::String,
                                                                QVariant(QStringLiteral("12,34,56"))));
        QVERIFY2(node.execute(), "「数据记录」算子在可用库上应当成功");

        // 宽窗口查询，与 DatabaseTest 同一口径（避免时区/格式造成的边界抖动）
        const QList<InspectionRecord> rows = AppDatabase::instance()->queryResults(
            QDateTime::currentDateTime().addYears(-1),
            QDateTime::currentDateTime().addDays(1),
            500);
        int found = 0;
        for (const InspectionRecord &r : rows) {
            if (r.flowName == flow) {
                ++found;
            }
        }
        qDebug().noquote() << QStringLiteral("P1-RECORD-STORED flow=%1 rows=%2").arg(flow).arg(found);
        QCOMPARE(found, 1);
    }

    // FormulaNode 的必填集 = 表达式引用到的 pN：这是"逐端口必填/可选"的唯一非默认实现，
    // 也是"旧项目里常量公式仍可用"的兼容出口。
    //
    // 两条各钉一半，缺一不可（都做过改坏自证）：
    //   · 口径（requiredInputDataPorts() 直接比对）：唯一能区分"p0 必填 / p1 可选"的一条。
    //     实测把 requiredInputDataPorts() 改成恒返回空集 ⇒ 变红就落在本段（FAIL 行见本函数）；
    //     而只把 processDataOutputs() 的空载守卫短路时，下面四条行为用例仍全绿——缺操作数时
    //     evaluate() 失败 → 零产出 → 被**产出守卫**兜住，结果一样，所以行为段区分不了口径。
    //   · 行为（execute() 成败）：钉住"口径判对了、而且真的作用到一轮执行上"。
    void formulaRequiredPortsFollowExpression()
    {
        struct PortCase { const char *expr; int ports[4]; int count; };
        const PortCase portCases[] = {
            { "2 * 3",            { },            0 },   // 无引用 ⇒ 零必填
            { "p0 + 1",           { 0 },          1 },
            { "p0 + p1 + 1",      { 0, 1 },       2 },
            { "pow(p0, 2) + p3",  { 0, 3 },       2 },   // 函数名 pow 不得被误判成引用
            { "p2 * p2",          { 2 },          1 },   // 重复引用只算一个端口
        };
        QStringList wrongSet;
        for (const PortCase &c : portCases) {
            FormulaNode node;
            node.init();
            node.setParam(QStringLiteral("expression"), QString::fromLatin1(c.expr));
            QSet<int> expected;
            for (int i = 0; i < c.count; ++i)
                expected.insert(c.ports[i]);
            const QSet<int> actual = node.requiredInputDataPorts();
            if (actual != expected) {
                const auto fmt = [](const QSet<int> &s) {
                    QList<int> v = s.values();
                    std::sort(v.begin(), v.end());
                    QStringList parts;
                    for (int x : v)
                        parts << QString::number(x);
                    return parts.join(QChar(','));
                };
                wrongSet << QStringLiteral("%1 → 实际[%2] 期望[%3]")
                              .arg(QString::fromLatin1(c.expr)).arg(fmt(actual)).arg(fmt(expected));
            }
        }
        QVERIFY2(wrongSet.isEmpty(),
                 qPrintable(QStringLiteral("公式节点必填端口集合算错：") + wrongSet.join(QStringLiteral("; "))));

        struct Case { const char *expr; bool feedP0; bool expectOk; };
        const Case cases[] = {
            { "2 * 3",        false, true },   // 无引用 ⇒ 零必填端口，空载也合法
            { "p0 + 1",       false, false },  // 引用 p0 却没接线 ⇒ 不得拿 0.0 算出个像样的数
            { "p0 + 1",       true,  true },
            { "p0 + p1 + 1",  true,  false },  // 只喂 p0：p1 仍必填
        };
        QStringList mismatched;
        for (const Case &c : cases) {
            FormulaNode node;
            node.init();
            node.setParam(QStringLiteral("expression"), QString::fromLatin1(c.expr));
            auto d = QSharedPointer<DataObject>::create(DataObject::DataType::Number, QVariant(7.0));
            if (c.feedP0)
                node.setInputData(0, d);
            const bool ok = node.execute();
            if (ok != c.expectOk)
                mismatched << QStringLiteral("%1/feedP0=%2 → ok=%3")
                                  .arg(QString::fromLatin1(c.expr)).arg(c.feedP0).arg(ok);
        }
        QVERIFY2(mismatched.isEmpty(),
                 qPrintable(QStringLiteral("公式节点必填口径不符：") + mismatched.join(QStringLiteral("; "))));
    }

    // 豁免的反向锁：DelayNode 空载必须仍绿。删掉 DelayNode.h 里两条 override 就会变红；
    // 把判据改成"无条件失败"也会变红——两个方向都要有用例挡着。
    void delayStaysGreenOnEmptyLoad()
    {
        NodeBase *node = makeNode(QStringLiteral("DelayNode"), this);
        QVERIFY(node != nullptr);
        QVERIFY2(node->execute(),
                 "延时是时间门控（循环体/暂停/节拍），`数据输入` 只是可选透传 ⇒ 空载必须仍成功");
        QVERIFY2(node->getParam(QStringLiteral("moduleStatus")).toBool(),
                 "成功轮必须置 moduleStatus=true（豁免只免掉必填/产出两条判据，不免掉状态位）");
        // 空载轮不得凭空造数据：透传 nothing 就是 nothing
        QVERIFY2(node->getOutputData(0).isNull(), "延时空载却吐出了数据对象（凭空结果）");
        delete node;
    }

    // ---- A5 第一步：把口径**量出来**，不预设结论 ----
    // 两道产出守卫住在两条不同的 process() 路径上：图像侧在 `HalconNode::process()`，
    // 数据侧在 `processDataOutputs()`（只有显式改用它的节点才走到）。
    // ⇒ "用基类 process() + 又声明了非图像输出端口"的节点，其数据端口无人看守：
    //   run() 里 `if (...) return;` 不写位时，基类只看图像产出就放行 = 绿灯 + 数据端口全空。
    // 本条先把这个集合量出来（谁、几个），再决定补守卫还是补带理由的豁免表。
    void baseProcessNodesWithDataPortsAreMeasured()
    {
        const HalconCpp::HImage himg = OpencvUtil::matToHimage(makePart());
        const QList<NodeRegistration> regs = NodeRegistry::instance().all();
        int candidates = 0;
        int guardedByImageContract = 0;
        QStringList exposed;
        QStringList bare;
        QStringList unguarded;

        for (const NodeRegistration &reg : regs) {
            if (kNeedsDeviceOrIo.contains(reg.id) || kFailsWithoutResource.contains(reg.id))
                continue;
            NodeBase *node = makeNode(reg.id, this);
            if (!node)
                continue;
            if (dataOnlyNode(node) && !kW2ExemptDataOnlyNodes.contains(reg.id)) {
                delete node;   // 已由 dataNodesFailOnEmptyLoad / dataNodesSucceedWithTypedInput 专测
                continue;
            }
            feedImage(node, himg);
            const bool ok = node->execute();
            const QList<Port *> outs = node->outputPorts();
            int dataPorts = 0;
            for (Port *p : outs) {
                if (p && p->dataType() != PortDataType::Image)
                    ++dataPorts;
            }
            if (dataPorts > 0) {
                ++candidates;
                auto *hn = qobject_cast<HalconNode *>(node);
                if (hn && hn->requiresImageOutput())
                    ++guardedByImageContract;
                else
                    unguarded << reg.id;
                if (ok) {
                    bool anyDataProduced = false;
                    bool anyPortProduced = false;
                    for (int i = 0; i < outs.size(); ++i) {
                        const bool empty = node->getOutputData(i).isNull()
                                           || (outs[i] && outs[i]->dataType() == PortDataType::Image
                                               && !node->getOutputData(i)->getHImage().IsInitialized());
                        if (empty)
                            continue;
                        anyPortProduced = true;
                        if (outs[i] && outs[i]->dataType() != PortDataType::Image)
                            anyDataProduced = true;
                    }
                    if (!anyDataProduced)
                        exposed << reg.id;
                    if (!anyPortProduced)
                        bare << reg.id;
                }
            }
            delete node;
        }
        // 口径落空等于什么都没测：这条断言保证下面的数字不是"0 个候选所以全绿"
        QVERIFY2(candidates > 0, "口径落空：注册表里没有任何节点声明非图像输出端口");
        qDebug().noquote()
            << QStringLiteral("A5-SCOPE candidates=%1 imageGuarded=%2 exposedDataPorts=%3 exposedAllPorts=%4")
                   .arg(candidates).arg(guardedByImageContract).arg(exposed.size()).arg(bare.size());
        qDebug().noquote() << QStringLiteral("A5-DATA ids=[%1]").arg(exposed.join(QStringLiteral(", ")));
        qDebug().noquote() << QStringLiteral("A5-BARE ids=[%1]").arg(bare.join(QStringLiteral(", ")));
        qDebug().noquote() << QStringLiteral("A5-UNGUARDED ids=[%1]")
                                  .arg(unguarded.join(QStringLiteral(", ")));
        // 闸：成功却全端口零产出的节点必须逐个出现在带理由的豁免表里（表见文件顶部）。
        QStringList unexpected;
        for (const QString &id : bare)
            if (!kZeroOutputOnSuccessExemptions.contains(id))
                unexpected << id;
        QVERIFY2(unexpected.isEmpty(),
                 qPrintable(QStringLiteral("新增\"成功但零产出\"节点（会把\"没算出东西\"显示成良品）：")
                            + unexpected.join(QStringLiteral(", "))));
    }

    void unconfiguredResourceNodesFail()
    {
        const HalconCpp::HImage himg = OpencvUtil::matToHimage(makePart());
        QStringList wronglySucceeded;
        for (auto it = kFailsWithoutResource.constBegin(); it != kFailsWithoutResource.constEnd(); ++it) {
            NodeBase *node = makeNode(it.key(), this);
            QVERIFY2(node != nullptr, qPrintable(it.key()));
            feedImage(node, himg);
            if (node->execute())
                wronglySucceeded << it.key();
            delete node;
        }
        QVERIFY2(wronglySucceeded.isEmpty(),
                 qPrintable(QStringLiteral("缺外部资源却判成功（会把\"没配模型\"显示成良品）：")
                            + wronglySucceeded.join(QStringLiteral(", "))));
    }

    // r19 P1-1：落库失败时批次落 JSONL，绝不静默丢
    void spillBatchWritesJsonl();
    void dataObjectInfersStringType();
    void logicFamilyChainHasIndependentTruthAndFailurePaths();
    void preprocessFamilyFailuresAndChain();
    void measurementFamilyFailuresAndChain();
    void openCvRegionAndRotateFamilyFailuresAndChain();
    void recognitionAndTrackingFamilyFailuresAndChain();
    void cropArithTrainingAndFeatureSearchFamilyFailuresAndChain();
    void defectAndAnomalyFamilyFailureCleanup();
    void positionTransformAndDistanceFiniteGuards();
    void dnnAndCountingFamilyFailureGuards();
    void directRunReasonResetForMeasureAndCalib();
    void genericImageOpsDirectRunStatusCleanup();
    void directRunReasonResetForOpencvFamily();
    void directRunReasonResetForMatchFamily();
    void writeFileDirectRunCleanup();
    void cameraIoDirectRunFailureClearsStaleOutputs();
    void conditionalScriptOutputDirectRunCleanup();
    void remainingAlgorithmDirectRunClearsStaleImagePort();
    void opencvDataDirectRunClearsStalePorts();
    void editMaskScopesFilterFamily();
    void calibrationAndMeasurementFailureCleanup();

private:
    /// 「数据记录」算子落库用的临时库目录（与生产 data/visionflow.db 隔离）。
    /// 注：进程结束时这条连接仍未关，临时目录可能删不掉——与 DatabaseTest 的 m_tempDir 同现状。
    QTemporaryDir m_dbDir;
};

// OP-054 LOGIC 数据族纵切：独立真值 + 失败路径（含"成功后失败不得残留上一轮"）
// + 参数序列化往返 + 跨节点组合链。
void NodeExecuteSmokeTest::logicFamilyChainHasIndependentTruthAndFailurePaths()
{
    auto makeNumber = [](double v) {
        return QSharedPointer<DataObject>::create(DataObject::DataType::Number, QVariant(v));
    };
    auto makeString = [](const QString &s) {
        return QSharedPointer<DataObject>::create(DataObject::DataType::String, QVariant(s));
    };
    auto makeArray = [](const QVariant &v) {
        return QSharedPointer<DataObject>::create(DataObject::DataType::Array, v);
    };

    // 1) Formula：p0*10+p1 独立真值 23；序列化往返后配置仍可复算同一结果
    FormulaNode formula;
    formula.init();
    formula.setParam(QStringLiteral("expression"), QStringLiteral("p0 * 10 + p1"));
    formula.setInputData(0, makeNumber(2.0));
    formula.setInputData(1, makeNumber(3.0));
    QVERIFY2(formula.execute(), "Formula 独立真值轮应成功");
    QCOMPARE(formula.getOutputData(0)->getData().toDouble(), 23.0);

    FormulaNode formulaReloaded;
    formulaReloaded.init();
    formulaReloaded.fromJson(formula.toJson());
    QCOMPARE(formulaReloaded.getParam(QStringLiteral("expression")).toString(),
             QStringLiteral("p0 * 10 + p1"));
    formulaReloaded.setInputData(0, makeNumber(2.0));
    formulaReloaded.setInputData(1, makeNumber(3.0));
    QVERIFY(formulaReloaded.execute());
    QCOMPARE(formulaReloaded.getOutputData(0)->getData().toDouble(), 23.0);

    // 求值失败必须判红写原因（不能只清输出）；下一轮成功作废旧原因
    formula.setParam(QStringLiteral("expression"), QStringLiteral("p0 +"));
    formula.setInputData(0, makeNumber(2.0));
    formula.setParam(QStringLiteral("moduleStatus"), true);
    formula.run();
    QVERIFY2(!formula.getParam(QStringLiteral("moduleStatus")).toBool(),
             "Formula 求值失败必须判红");
    QVERIFY2(!formula.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "Formula 求值失败必须写原因");
    QVERIFY2(!formula.getOutputData(0), "Formula 求值失败不得发布输出");
    formula.setParam(QStringLiteral("expression"), QStringLiteral("p0 + 1"));
    // 不预置 moduleStatus：直接 run() 失败→成功后必须自行恢复 true
    formula.run();
    QVERIFY2(formula.getParam(QStringLiteral("moduleStatus")).toBool(),
             "Formula 恢复合法表达式后应成功");
    QVERIFY2(formula.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "Formula 失败→成功不得残留原因");

    // 2) Filter：23>=20 true；19>=20 false；非数值输入必须显式失败且不残留上一轮
    FilterNode filter;
    filter.init();
    filter.setParam(QStringLiteral("operator"), QStringLiteral(">="));
    filter.setParam(QStringLiteral("threshold"), 20.0);
    filter.setInputData(0, makeNumber(23.0));
    QVERIFY(filter.execute());
    QCOMPARE(filter.getOutputData(0)->getData().toBool(), true);
    filter.setInputData(0, makeNumber(19.0));
    QVERIFY(filter.execute());
    QCOMPARE(filter.getOutputData(0)->getData().toBool(), false);
    filter.setInputData(0, makeString(QStringLiteral("not-a-number")));
    QVERIFY2(!filter.execute(), "Filter 非数值输入必须失败，不能静默输出 false");
    QVERIFY2(!filter.getOutputData(0), "Filter 失败轮不得残留上一轮输出");
    QVERIFY2(filter.getParam(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("数值")),
             qPrintable(filter.getParam(QStringLiteral("lastError")).toString()));
    // 直接 run()（不经 process 清场）失败→成功必须自行恢复状态并作废旧原因
    filter.setInputData(0, makeNumber(23.0));
    filter.run();
    QVERIFY2(filter.getParam(QStringLiteral("moduleStatus")).toBool(),
             "Filter 直接 run 失败→成功后 moduleStatus 必须恢复 true");
    QVERIFY2(filter.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "Filter 直接 run 成功轮不得残留上一轮原因");
    QVERIFY(filter.getOutputData(0));
    // 直接 run() 成功→失败也必须清掉上一轮输出
    filter.setInputData(0, makeString(QStringLiteral("not-a-number")));
    filter.run();
    QVERIFY2(!filter.getParam(QStringLiteral("moduleStatus")).toBool(),
             "Filter 直接 run 非数值必须判红");
    QVERIFY2(!filter.getOutputData(0),
             "Filter 直接 run 失败轮不得残留上一轮输出");
    filter.setInputData(0, makeNumber(23.0));
    filter.run();
    QVERIFY2(filter.getParam(QStringLiteral("moduleStatus")).toBool()
                 && filter.getOutputData(0)
                 && filter.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "Filter 直接 run 失败→成功未恢复输出/状态或残留原因");

    FilterNode filterReloaded;
    filterReloaded.init();
    filterReloaded.fromJson(filter.toJson());
    QCOMPARE(filterReloaded.getParam(QStringLiteral("operator")).toString(), QStringLiteral(">="));
    QCOMPARE(filterReloaded.getParam(QStringLiteral("threshold")).toDouble(), 20.0);
    filterReloaded.setInputData(0, makeNumber(23.0));
    QVERIFY(filterReloaded.execute());
    QCOMPARE(filterReloaded.getOutputData(0)->getData().toBool(), true);

    // 3) Sort：数组降序/字符串数字数组独立真值；非法项必须显式失败，不能静默丢项
    SortNode sort;
    sort.init();
    sort.setParam(QStringLiteral("order"), QStringLiteral("desc"));
    sort.setInputData(0, makeArray(QVariant::fromValue(QVector<double>{3.0, 1.0, 2.0})));
    QVERIFY(sort.execute());
    QCOMPARE(sort.getOutputData(0)->getData().value<QVector<double>>(),
             (QVector<double>{3.0, 2.0, 1.0}));
    sort.setInputData(0, makeArray(QVariant::fromValue(
        QStringList{QStringLiteral("10"), QStringLiteral("oops"), QStringLiteral("30")})));
    QVERIFY2(!sort.execute(), "Sort 字符串数组含非数值项必须失败，不能静默丢弃后成功");
    QVERIFY2(!sort.getOutputData(0), "Sort 失败轮不得残留上一轮数组");
    QVERIFY2(sort.getParam(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("非数值")),
             qPrintable(sort.getParam(QStringLiteral("lastError")).toString()));
    // 直接 run() 失败→成功必须自行恢复状态并作废旧原因
    sort.setInputData(0, makeArray(QVariant::fromValue(QVector<double>{3.0, 1.0})));
    sort.run();
    QVERIFY2(sort.getParam(QStringLiteral("moduleStatus")).toBool(),
             "Sort 直接 run 失败→成功后 moduleStatus 必须恢复 true");
    QVERIFY2(sort.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "Sort 直接 run 成功轮不得残留上一轮原因");
    QVERIFY(sort.getOutputData(0));
    // 直接 run() 成功→失败也必须清掉上一轮输出
    sort.setInputData(0, makeArray(QVariant::fromValue(
        QStringList{QStringLiteral("10"), QStringLiteral("oops")})));
    sort.run();
    QVERIFY2(!sort.getParam(QStringLiteral("moduleStatus")).toBool(),
             "Sort 直接 run 非数值项必须判红");
    QVERIFY2(!sort.getOutputData(0),
             "Sort 直接 run 失败轮不得残留上一轮输出");
    sort.setInputData(0, makeArray(QVariant::fromValue(QVector<double>{3.0, 1.0})));
    sort.run();
    QVERIFY2(sort.getParam(QStringLiteral("moduleStatus")).toBool()
                 && sort.getOutputData(0)
                 && sort.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "Sort 直接 run 失败→成功未恢复输出/状态或残留原因");

    SortNode sortReloaded;
    sortReloaded.init();
    sortReloaded.fromJson(sort.toJson());
    QCOMPARE(sortReloaded.getParam(QStringLiteral("order")).toString(), QStringLiteral("desc"));
    sortReloaded.setInputData(0, makeArray(QVariant::fromValue(
        QStringList{QStringLiteral("10"), QStringLiteral("2"), QStringLiteral("30")})));
    QVERIFY(sortReloaded.execute());
    QCOMPARE(sortReloaded.getOutputData(0)->getData().value<QVector<double>>(),
             (QVector<double>{30.0, 10.0, 2.0}));

    // 4) Counter：number 模式阈值 5，输入 6 计 1、输入 4 不增；参数序列化往返保留
    CounterNode counter;
    counter.init();
    counter.setParam(QStringLiteral("conditionMode"), QStringLiteral("number"));
    counter.setParam(QStringLiteral("threshold"), 5.0);
    counter.setInputData(0, makeNumber(6.0));
    QVERIFY(counter.execute());
    QCOMPARE(counter.getOutputData(0)->getData().toDouble(), 1.0);
    counter.setInputData(0, makeNumber(4.0));
    QVERIFY(counter.execute());
    QCOMPARE(counter.getOutputData(0)->getData().toDouble(), 1.0);
    CounterNode counterReloaded;
    counterReloaded.init();
    counterReloaded.fromJson(counter.toJson());
    QCOMPARE(counterReloaded.getParam(QStringLiteral("conditionMode")).toString(),
             QStringLiteral("number"));
    QCOMPARE(counterReloaded.getParam(QStringLiteral("threshold")).toDouble(), 5.0);

    // 5) Classify：低/中/高三段独立真值；非数值输入显式失败无输出并写原因
    ClassifyNode classify;
    classify.init();
    classify.setParam(QStringLiteral("thresholdLow"), 10.0);
    classify.setParam(QStringLiteral("thresholdHigh"), 20.0);
    classify.setParam(QStringLiteral("nameLow"), QStringLiteral("L"));
    classify.setParam(QStringLiteral("nameMid"), QStringLiteral("M"));
    classify.setParam(QStringLiteral("nameHigh"), QStringLiteral("H"));
    const QList<QPair<double, QString>> classifyCases{
        {5.0, QStringLiteral("L")}, {15.0, QStringLiteral("M")}, {25.0, QStringLiteral("H")}};
    for (const auto &item : classifyCases) {
        classify.setInputData(0, makeNumber(item.first));
        QVERIFY(classify.execute());
        QCOMPARE(classify.getOutputData(0)->getData().toString(), item.second);
    }
    classify.setInputData(0, makeString(QStringLiteral("bad")));
    QVERIFY2(!classify.execute(), "Classify 非数值输入必须失败");
    QVERIFY2(!classify.getOutputData(0), "Classify 失败轮不得残留上一轮分类");
    QVERIFY(!classify.getParam(QStringLiteral("lastError")).toString().isEmpty());
    // 直接 run() 失败→成功必须自行恢复状态并作废旧原因
    classify.setInputData(0, makeNumber(15.0));
    classify.run();
    QVERIFY2(classify.getParam(QStringLiteral("moduleStatus")).toBool(),
             "Classify 直接 run 失败→成功后 moduleStatus 必须恢复 true");
    QVERIFY2(classify.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "Classify 直接 run 成功轮不得残留上一轮原因");
    QVERIFY(classify.getOutputData(0));
    // 直接 run() 成功→失败也必须清掉上一轮输出
    classify.setInputData(0, makeString(QStringLiteral("bad")));
    classify.run();
    QVERIFY2(!classify.getParam(QStringLiteral("moduleStatus")).toBool(),
             "Classify 直接 run 非数值必须判红");
    QVERIFY2(!classify.getOutputData(0),
             "Classify 直接 run 失败轮不得残留上一轮分类");
    classify.setInputData(0, makeNumber(15.0));
    classify.run();
    QVERIFY2(classify.getParam(QStringLiteral("moduleStatus")).toBool()
                 && classify.getOutputData(0)
                 && classify.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "Classify 直接 run 失败→成功未恢复输出/状态或残留原因");

    // 6) Format：占位符替换 + 后缀 + 参数序列化往返
    FormatNode format;
    format.init();
    format.setParam(QStringLiteral("template"), QStringLiteral("{name}:{value}"));
    format.setParam(QStringLiteral("outputSuffix"), QStringLiteral("\r\n"));
    format.setInputData(0, makeString(QStringLiteral("{\"name\":\"A\",\"value\":12}")));
    QVERIFY(format.execute());
    QCOMPARE(format.getOutputData(0)->getData().toString(), QStringLiteral("A:12\r\n"));
    FormatNode formatReloaded;
    formatReloaded.init();
    formatReloaded.fromJson(format.toJson());
    QCOMPARE(formatReloaded.getParam(QStringLiteral("template")).toString(),
             QStringLiteral("{name}:{value}"));
    QCOMPARE(formatReloaded.getParam(QStringLiteral("outputSuffix")).toString(),
             QStringLiteral("\r\n"));

    // 直接 run()：成功写出结果后，空模板+空输入轮不得残留上一轮输出（run 内只 return）
    format.setInputData(0, makeString(QStringLiteral("{\"name\":\"A\",\"value\":12}")));
    format.setParam(QStringLiteral("moduleStatus"), true);
    format.run();
    QVERIFY(format.getOutputData(0));
    format.setParam(QStringLiteral("template"), QString());
    format.setInputData(0, QSharedPointer<DataObject>());
    format.run();
    QVERIFY2(!format.getOutputData(0),
             "Format 空模板+空输入直接 run 不得残留上一轮输出");

    // 7) 组合链：Formula -> Filter -> Counter -> Format，逐级消费上游真实输出
    FormulaNode chainFormula;
    chainFormula.init();
    chainFormula.setParam(QStringLiteral("expression"), QStringLiteral("p0 * 10 + p1"));
    chainFormula.setInputData(0, makeNumber(2.0));
    chainFormula.setInputData(1, makeNumber(3.0));
    QVERIFY(chainFormula.execute());

    FilterNode chainFilter;
    chainFilter.init();
    chainFilter.setParam(QStringLiteral("operator"), QStringLiteral(">="));
    chainFilter.setParam(QStringLiteral("threshold"), 20.0);
    chainFilter.setInputData(0, chainFormula.getOutputData(0));
    QVERIFY(chainFilter.execute());
    QCOMPARE(chainFilter.getOutputData(0)->getData().toBool(), true);

    CounterNode chainCounter;
    chainCounter.init();
    chainCounter.setParam(QStringLiteral("conditionMode"), QStringLiteral("number"));
    chainCounter.setParam(QStringLiteral("threshold"), 1.0);
    chainCounter.setInputData(0, chainFilter.getOutputData(0));
    QVERIFY(chainCounter.execute());
    QCOMPARE(chainCounter.getOutputData(0)->getData().toDouble(), 1.0);

    FormatNode chainFormat;
    chainFormat.init();
    chainFormat.setParam(QStringLiteral("template"), QStringLiteral("count={count}"));
    chainFormat.setParam(QStringLiteral("outputSuffix"), QStringLiteral(";"));
    chainFormat.setInputData(0, makeString(QStringLiteral("{\"count\":%1}")
                                              .arg(chainCounter.getOutputData(0)->getData().toInt())));
    QVERIFY(chainFormat.execute());
    QCOMPARE(chainFormat.getOutputData(0)->getData().toString(), QStringLiteral("count=1;"));
}

// OP-054 图像/ROI/预处理族纵切：4 通道非法输入必须有可读原因且无输出残留、
// 越界 ROI 不得静默返回原图、只支持 8 位的增强算子必须显式拒绝 16 位、
// 自定义 process() 节点成功后失败不得残留上一轮输出、参数序列化往返与组合链独立真值。
void NodeExecuteSmokeTest::preprocessFamilyFailuresAndChain()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    // 收集全部契约失败而不在第一处中断：红臂一次看清本族所有缺口。
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    // 4 通道图：himageToMat 只支持 1/3 通道，供各预处理节点验证非法输入的显式失败路径。
    QSharedPointer<DataObject> fourChannel;
    {
        ChannelMergeNode merge;
        merge.init();
        for (int i = 0; i < 4; ++i) {
            merge.setInputData(i, makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(40 + i * 30))));
        }
        QVERIFY2(merge.execute(), "通道合并 4 路应成功");
        fourChannel = merge.getOutputData(0);
        QVERIFY(fourChannel && fourChannel->getHImage().IsInitialized());
    }

    // 1) 非法/不支持输入：必须失败、写可读 lastError、moduleStatus=false 且不发布输出
    using NodeFactory = std::function<HalconNode *()>;
    const QVector<QPair<QString, NodeFactory>> invalidInputCases = {
        {QStringLiteral("图像缩放"), [] { return new ResizeNode; }},
        {QStringLiteral("图像镜像"), [] { return new MirrorNode; }},
        {QStringLiteral("图像平移"), [] { return new TranslateImageNode; }},
        {QStringLiteral("灰度拉伸"), [] { return new GrayStretchNode; }},
        {QStringLiteral("对比度拉伸"), [] { return new ContrastStretchNode; }},
        {QStringLiteral("锐化"), [] { return new SharpenNode; }},
        {QStringLiteral("直方图均衡"), [] { return new HistogramEqualizeNode; }},
        {QStringLiteral("图像求反"), [] { return new ImageInvertNode; }},
        {QStringLiteral("类型转换"), [] { return new ConvertImageNode; }},
        {QStringLiteral("图像减法"), [] { return new ImageSubNode; }},
        {QStringLiteral("图像除法"), [] { return new ImageDivNode; }},
    };
    for (const auto &item : invalidInputCases) {
        std::unique_ptr<HalconNode> node(item.second());
        node->init();
        node->setInputData(0, fourChannel);
        const bool ok = node->execute();
        const QString why = node->getParam(QStringLiteral("lastError")).toString();
        check(!ok, item.first + QStringLiteral("：4 通道非法输入必须显式失败"));
        check(!why.trimmed().isEmpty(),
              item.first + QStringLiteral("：失败必须写可读 lastError"));
        check(!node->getOutputData(0),
              item.first + QStringLiteral("：失败轮不得残留/发布输出"));
        check(!node->getParam(QStringLiteral("moduleStatus")).toBool(),
              item.first + QStringLiteral("：失败轮 moduleStatus 必须为 false"));
    }

    // 1c) 直接 run()（不经 process 的每轮清场）：合法成功 → 4 通道失败写原因 →
    //     成功必须清原因 → 缺图必须判红写原因。逐个钉住预处理族的入口原因复位。
    {
        struct DirectCase
        {
            QString label;
            NodeFactory make;
            bool twoInputs = false;
        };
        const QVector<DirectCase> directCases = {
            {QStringLiteral("图像缩放"), [] { return new ResizeNode; }, false},
            {QStringLiteral("图像镜像"), [] { return new MirrorNode; }, false},
            {QStringLiteral("图像平移"), [] { return new TranslateImageNode; }, false},
            {QStringLiteral("模糊"), [] { return new BlurNode; }, false},
            {QStringLiteral("中值滤波"), [] { return new MedianFilterNode; }, false},
            {QStringLiteral("灰度拉伸"), [] { return new GrayStretchNode; }, false},
            {QStringLiteral("对比度拉伸"), [] { return new ContrastStretchNode; }, false},
            {QStringLiteral("锐化"), [] { return new SharpenNode; }, false},
            {QStringLiteral("直方图均衡"), [] { return new HistogramEqualizeNode; }, false},
            {QStringLiteral("图像求反"), [] { return new ImageInvertNode; }, false},
            {QStringLiteral("类型转换"), [] { return new ConvertImageNode; }, false},
            {QStringLiteral("图像减法"), [] { return new ImageSubNode; }, true},
            {QStringLiteral("图像除法"), [] { return new ImageDivNode; }, true},
        };
        const auto part = makeImage(makePart());
        const HObject noImage;
        for (const DirectCase &item : directCases) {
            std::unique_ptr<HalconNode> node(item.make());
            node->init();
            if (item.twoInputs)
                node->setInputData(1, part);
            auto runWith = [&](const HObject &img) {
                node->setInputImage(img);
                // 与 process() 的“成功默认值”契约对齐：失败必须由 run() 显式写 false。
                node->setParam(QStringLiteral("moduleStatus"), true);
                node->run();
            };
            runWith(part->getHImage());
            check(node->getParam(QStringLiteral("moduleStatus")).toBool()
                      && node->getParam(QStringLiteral("lastError")).toString().isEmpty(),
                  item.label + QStringLiteral("：直接 run 合法输入应成功且无原因"));
            runWith(fourChannel->getHImage());
            check(!node->getParam(QStringLiteral("moduleStatus")).toBool()
                      && !node->getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
                  item.label + QStringLiteral("：直接 run 4 通道必须判红并写原因"));
            runWith(part->getHImage());
            const QString stale = node->getParam(QStringLiteral("lastError")).toString();
            check(node->getParam(QStringLiteral("moduleStatus")).toBool() && stale.isEmpty(),
                  item.label + QStringLiteral("：直接 run 失败→成功残留原因=") + stale);
            runWith(noImage);
            const QString missing = node->getParam(QStringLiteral("lastError")).toString();
            check(!node->getParam(QStringLiteral("moduleStatus")).toBool()
                      && missing.contains(QStringLiteral("输入图像")),
                  item.label + QStringLiteral("：直接 run 缺图必须判红并写原因，实际=") + missing);
        }

        // 通道拆分是自定义 process()：失败→成功同样不得残留原因。
        ChannelSplitNode split;
        split.init();
        split.setParam(QStringLiteral("colorSpace"), 1);   // HSV 需要恰好 3 通道
        split.setInputData(0, fourChannel);
        check(!split.execute(), QStringLiteral("通道拆分：HSV + 4 通道必须失败"));
        check(!split.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("通道拆分：失败必须写原因"));
        split.setParam(QStringLiteral("colorSpace"), 0);
        split.setInputData(0, part);
        check(split.execute(), QStringLiteral("通道拆分：合法输入必须成功"));
        check(split.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("通道拆分：失败→成功残留原因=")
                  + split.getParam(QStringLiteral("lastError")).toString());
    }

    // 1b) 图像减法/除法：第二图尺寸不一致必须写原因（旧实现只 Clear 输出）
    {
        ImageSubNode sub;
        sub.init();
        sub.setInputData(0, makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(100))));
        sub.setInputData(1, makeImage(cv::Mat(4, 4, CV_8UC1, cv::Scalar(50))));
        check(!sub.execute(), QStringLiteral("图像减法：尺寸不一致必须失败"));
        check(!sub.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("图像减法：尺寸不一致必须写 lastError"));
        check(!sub.getOutputData(0), QStringLiteral("图像减法：失败轮不得发布输出"));

        ImageDivNode div;
        div.init();
        div.setInputData(0, makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(100))));
        div.setInputData(1, makeImage(cv::Mat(4, 4, CV_8UC1, cv::Scalar(2))));
        check(!div.execute(), QStringLiteral("图像除法：尺寸不一致必须失败"));
        check(!div.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("图像除法：尺寸不一致必须写 lastError"));
        check(!div.getOutputData(0), QStringLiteral("图像除法：失败轮不得发布输出"));
    }

    // 2) ROI 完全越出图像：不得静默按全图/原图成功；合法 ROI 仍应成功
    const QVector<QPair<QString, NodeFactory>> roiCases = {
        {QStringLiteral("模糊"), [] { return new BlurNode; }},
        {QStringLiteral("中值滤波"), [] { return new MedianFilterNode; }},
        {QStringLiteral("锐化"), [] { return new SharpenNode; }},
        {QStringLiteral("灰度拉伸"), [] { return new GrayStretchNode; }},
        {QStringLiteral("对比度拉伸"), [] { return new ContrastStretchNode; }},
        {QStringLiteral("直方图均衡"), [] { return new HistogramEqualizeNode; }},
    };
    for (const auto &item : roiCases) {
        std::unique_ptr<HalconNode> node(item.second());
        node->init();
        node->setParam(QStringLiteral("roiRectRow"), 100);
        node->setParam(QStringLiteral("roiRectCol"), 100);
        node->setParam(QStringLiteral("roiRectWidth"), 8);
        node->setParam(QStringLiteral("roiRectHeight"), 8);
        node->setInputData(0, makeImage(cv::Mat(16, 16, CV_8UC1, cv::Scalar(80))));
        check(!node->execute(), item.first + QStringLiteral("：越界 ROI 必须失败"));
        check(node->getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("检测区域")),
              item.first + QStringLiteral("：越界 ROI 必须写可读原因"));
        check(!node->getOutputData(0),
              item.first + QStringLiteral("：越界 ROI 失败轮不得残留输出"));

        node->setParam(QStringLiteral("roiRectRow"), 4);
        node->setParam(QStringLiteral("roiRectCol"), 4);
        node->setInputData(0, makeImage(cv::Mat(16, 16, CV_8UC1, cv::Scalar(80))));
        check(node->execute(), item.first + QStringLiteral("：合法 ROI 必须仍成功"));
    }

    // 3) 只支持 8 位的增强算子：16 位输入必须显式拒绝并给可读原因
    {
        ContrastStretchNode contrast;
        contrast.init();
        contrast.setParam(QStringLiteral("contrastFactor"), 200);
        contrast.setInputData(0, makeImage(cv::Mat(8, 8, CV_16UC1, cv::Scalar(1000))));
        check(!contrast.execute(),
              QStringLiteral("对比度拉伸：16 位输入必须显式失败，不能饱和截断成 8 位"));
        check(contrast.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("8 位")),
              QStringLiteral("对比度拉伸：16 位拒绝原因应说明只支持 8 位，实际=")
                  + contrast.getParam(QStringLiteral("lastError")).toString());
        check(!contrast.getOutputData(0), QStringLiteral("对比度拉伸：16 位失败轮不得发布输出"));

        SharpenNode sharpen;
        sharpen.init();
        sharpen.setParam(QStringLiteral("sharpenStrength"), 200);
        sharpen.setInputData(0, makeImage(cv::Mat(8, 8, CV_16UC1, cv::Scalar(1000))));
        check(!sharpen.execute(), QStringLiteral("锐化：16 位输入必须显式失败"));
        check(sharpen.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("8 位")),
              QStringLiteral("锐化：16 位拒绝原因应说明只支持 8 位，实际=")
                  + sharpen.getParam(QStringLiteral("lastError")).toString());
        check(!sharpen.getOutputData(0), QStringLiteral("锐化：16 位失败轮不得发布输出"));

        HistogramEqualizeNode equalize;
        equalize.init();
        equalize.setInputData(0, makeImage(cv::Mat(8, 8, CV_16UC1, cv::Scalar(1000))));
        check(!equalize.execute(), QStringLiteral("直方图均衡：16 位输入必须显式失败"));
        check(equalize.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("8 位")),
              QStringLiteral("直方图均衡：16 位拒绝原因应说明只支持 8 位，实际=")
                  + equalize.getParam(QStringLiteral("lastError")).toString());
        check(!equalize.getOutputData(0), QStringLiteral("直方图均衡：16 位失败轮不得发布输出"));
    }

    // 3b) 灰度拉伸的宽位深路径：16 位输入按目标均值/标准差归一化为 8 位（保留能力）
    {
        GrayStretchNode gray;
        gray.init();
        cv::Mat wide(8, 8, CV_16UC1, cv::Scalar(1000));
        wide(cv::Rect(4, 0, 4, 8)).setTo(cv::Scalar(1400));   // 均值 1200、标准差 200
        gray.setInputData(0, makeImage(wide));
        QVERIFY2(gray.execute(), "灰度拉伸：16 位输入应归一化为 8 位输出");
        const auto outObj = gray.getOutputData(0);
        QVERIFY(outObj);
        const cv::Mat out = OpencvUtil::himageToMat(outObj->getHImage());
        QCOMPARE(out.type(), CV_8UC1);
        QVERIFY2(qAbs(int(out.at<uchar>(0, 0)) - 108) <= 1,
                 qPrintable(QStringLiteral("16 位归一化暗区=%1").arg(int(out.at<uchar>(0, 0)))));
        QVERIFY2(qAbs(int(out.at<uchar>(0, 7)) - 148) <= 1,
                 qPrintable(QStringLiteral("16 位归一化亮区=%1").arg(int(out.at<uchar>(0, 7)))));
    }

    // 4) 自定义 process()：成功后失败必须清空上一轮输出（不得把上一轮图给下游）
    {
        ColorConversionNode conv;
        conv.init();
        conv.setInputData(0, makeImage(cv::Mat(6, 6, CV_8UC3, cv::Scalar(10, 20, 30))));
        QVERIFY2(conv.execute(), "颜色转换：正常 RGB→灰度应成功");
        QVERIFY(conv.getOutputData(0));
        conv.setInputData(0, QSharedPointer<DataObject>());
        check(!conv.execute(), QStringLiteral("颜色转换：空输入必须失败"));
        check(!conv.getOutputData(0), QStringLiteral("颜色转换：失败轮不得残留上一轮输出数据"));
        check(!HImage(conv.getOutputImage()).IsInitialized(),
              QStringLiteral("颜色转换：失败轮不得残留上一轮输出图像"));
        check(!conv.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("颜色转换：失败必须写 lastError"));

        ChannelSplitNode split;
        split.init();
        split.setInputData(0, makeImage(cv::Mat(6, 6, CV_8UC3, cv::Scalar(10, 20, 30))));
        QVERIFY2(split.execute(), "通道拆分：3 通道输入应成功");
        QVERIFY(split.getOutputData(0));
        split.setInputData(0, QSharedPointer<DataObject>());
        check(!split.execute(), QStringLiteral("通道拆分：空输入必须失败"));
        for (int port = 0; port < 4; ++port) {
            check(!split.getOutputData(port),
                  QStringLiteral("通道拆分：失败轮端口 %1 不得残留上一轮输出").arg(port));
        }
        check(!split.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("通道拆分：失败必须写 lastError"));

        ChannelMergeNode merge;
        merge.init();
        merge.setInputData(0, makeImage(cv::Mat(6, 6, CV_8UC1, cv::Scalar(70))));
        merge.setInputData(1, makeImage(cv::Mat(6, 6, CV_8UC1, cv::Scalar(90))));
        QVERIFY2(merge.execute(), "通道合并：2 通道输入应成功");
        QVERIFY(merge.getOutputData(0));
        merge.setInputData(1, QSharedPointer<DataObject>());
        check(!merge.execute(), QStringLiteral("通道合并：只剩 1 通道必须失败"));
        check(!merge.getOutputData(0), QStringLiteral("通道合并：失败轮不得残留上一轮输出数据"));
        check(!HImage(merge.getOutputImage()).IsInitialized(),
              QStringLiteral("通道合并：失败轮不得残留上一轮输出图像"));
        check(!merge.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("通道合并：失败必须写 lastError"));
    }

    // 5) 参数序列化往返：改名参数恢复后可复算同一语义结果
    {
        ResizeNode resize;
        resize.init();
        resize.setParam(QStringLiteral("widthValue"), 64);
        resize.setParam(QStringLiteral("heightValue"), 32);
        resize.setParam(QStringLiteral("interType"), 0);
        resize.setParam(QStringLiteral("antiAliasing"), true);
        ResizeNode resizeReloaded;
        resizeReloaded.init();
        resizeReloaded.fromJson(resize.toJson());
        QCOMPARE(resizeReloaded.getParam(QStringLiteral("widthValue")).toInt(), 64);
        QCOMPARE(resizeReloaded.getParam(QStringLiteral("heightValue")).toInt(), 32);
        QCOMPARE(resizeReloaded.getParam(QStringLiteral("interType")).toInt(), 0);
        QCOMPARE(resizeReloaded.getParam(QStringLiteral("antiAliasing")).toBool(), true);
        resizeReloaded.setInputData(0, makeImage(cv::Mat(20, 20, CV_8UC1, cv::Scalar(120))));
        QVERIFY2(resizeReloaded.execute(), "缩放序列化往返后应可执行");
        const cv::Mat resized =
            OpencvUtil::himageToMat(resizeReloaded.getOutputData(0)->getHImage());
        QCOMPARE(resized.cols, 64);
        QCOMPARE(resized.rows, 32);

        MirrorNode mirror;
        mirror.init();
        mirror.setParam(QStringLiteral("mirrorOrientation"), 2);
        MirrorNode mirrorReloaded;
        mirrorReloaded.init();
        mirrorReloaded.fromJson(mirror.toJson());
        QCOMPARE(mirrorReloaded.getParam(QStringLiteral("mirrorOrientation")).toInt(), 2);
        cv::Mat corner(4, 5, CV_8UC1, cv::Scalar(0));
        corner.at<uchar>(0, 0) = 255;
        mirrorReloaded.setInputData(0, makeImage(corner));
        QVERIFY2(mirrorReloaded.execute(), "镜像序列化往返后应可执行");
        const cv::Mat flipped =
            OpencvUtil::himageToMat(mirrorReloaded.getOutputData(0)->getHImage());
        QCOMPARE(flipped.cols, 5);
        QCOMPARE(flipped.rows, 4);
        QCOMPARE(int(flipped.at<uchar>(3, 4)), 255);

        ImageSubNode sub;
        sub.init();
        sub.setParam(QStringLiteral("value"), 25.0);
        ImageSubNode subReloaded;
        subReloaded.init();
        subReloaded.fromJson(sub.toJson());
        QCOMPARE(subReloaded.getParam(QStringLiteral("value")).toDouble(), 25.0);
        subReloaded.setInputData(0, makeImage(cv::Mat(3, 3, CV_8UC1, cv::Scalar(100))));
        QVERIFY2(subReloaded.execute(), "图像减法序列化往返后应可执行");
        QCOMPARE(int(OpencvUtil::himageToMat(subReloaded.getOutputData(0)->getHImage())
                         .at<uchar>(0, 0)),
                 75);

        ColorConversionNode conv;
        conv.init();
        conv.setParam(QStringLiteral("conversionType"), 3);   // 灰度转 RGB
        ColorConversionNode convReloaded;
        convReloaded.init();
        convReloaded.fromJson(conv.toJson());
        QCOMPARE(convReloaded.getParam(QStringLiteral("conversionType")).toInt(), 3);
        convReloaded.setInputData(0, makeImage(cv::Mat(4, 4, CV_8UC1, cv::Scalar(80))));
        QVERIFY2(convReloaded.execute(), "颜色转换序列化往返后应可执行");
        const cv::Mat rgb =
            OpencvUtil::himageToMat(convReloaded.getOutputData(0)->getHImage());
        QCOMPARE(rgb.channels(), 3);
        QCOMPARE(int(rgb.at<cv::Vec3b>(0, 0)[0]), 80);
        QCOMPARE(int(rgb.at<cv::Vec3b>(0, 0)[1]), 80);
        QCOMPARE(int(rgb.at<cv::Vec3b>(0, 0)[2]), 80);

        ChannelSplitNode split;
        split.init();
        split.setParam(QStringLiteral("colorSpace"), 1);
        ChannelSplitNode splitReloaded;
        splitReloaded.init();
        splitReloaded.fromJson(split.toJson());
        QCOMPARE(splitReloaded.getParam(QStringLiteral("colorSpace")).toInt(), 1);
    }

    // 5b) 几何变换最近邻真值（OP-051：缩放/镜像/平移必须验数值，不能只验尺寸或截图）。
    //     2×2 源图 {10,20;30,40}；8×8 最近邻放大后每个源像素是 4×4 整块。
    {
        cv::Mat small(2, 2, CV_8UC1);
        small.at<uchar>(0, 0) = 10;
        small.at<uchar>(0, 1) = 20;
        small.at<uchar>(1, 0) = 30;
        small.at<uchar>(1, 1) = 40;
        auto readOut = [](HalconNode &n) -> cv::Mat {
            const auto obj = n.getOutputData(0);
            return (obj && obj->getHImage().IsInitialized())
                       ? OpencvUtil::himageToMat(obj->getHImage())
                       : cv::Mat();
        };

        ResizeNode resize;
        resize.init();
        resize.setParam(QStringLiteral("widthValue"), 8);
        resize.setParam(QStringLiteral("heightValue"), 8);
        resize.setParam(QStringLiteral("interType"), 0);       // 最近邻
        resize.setParam(QStringLiteral("antiAliasing"), false);
        resize.setInputData(0, makeImage(small));
        check(resize.execute(), QStringLiteral("图像缩放：最近邻放大应成功"));
        const cv::Mat up = readOut(resize);
        check(up.size() == cv::Size(8, 8)
                  && int(up.at<uchar>(0, 0)) == 10 && int(up.at<uchar>(3, 3)) == 10
                  && int(up.at<uchar>(0, 4)) == 20 && int(up.at<uchar>(4, 0)) == 30
                  && int(up.at<uchar>(7, 7)) == 40,
              QStringLiteral("图像缩放：2×2→8×8 最近邻应保持 4×4 整块真值"));

        MirrorNode mirror;
        mirror.init();
        mirror.setInputData(0, makeImage(small));
        mirror.setParam(QStringLiteral("mirrorOrientation"), 0);   // 水平
        check(mirror.execute(), QStringLiteral("图像镜像：水平应成功"));
        cv::Mat m = readOut(mirror);
        check(int(m.at<uchar>(0, 0)) == 20 && int(m.at<uchar>(0, 1)) == 10
                  && int(m.at<uchar>(1, 0)) == 40 && int(m.at<uchar>(1, 1)) == 30,
              QStringLiteral("图像镜像：水平翻转真值不符"));
        mirror.setParam(QStringLiteral("mirrorOrientation"), 1);   // 垂直
        check(mirror.execute(), QStringLiteral("图像镜像：垂直应成功"));
        m = readOut(mirror);
        check(int(m.at<uchar>(0, 0)) == 30 && int(m.at<uchar>(0, 1)) == 40
                  && int(m.at<uchar>(1, 0)) == 10 && int(m.at<uchar>(1, 1)) == 20,
              QStringLiteral("图像镜像：垂直翻转真值不符"));
        mirror.setParam(QStringLiteral("mirrorOrientation"), 2);   // 水平垂直
        check(mirror.execute(), QStringLiteral("图像镜像：水平垂直应成功"));
        m = readOut(mirror);
        check(int(m.at<uchar>(0, 0)) == 40 && int(m.at<uchar>(0, 1)) == 30
                  && int(m.at<uchar>(1, 0)) == 20 && int(m.at<uchar>(1, 1)) == 10,
              QStringLiteral("图像镜像：水平垂直翻转真值不符"));

        TranslateImageNode translate;
        translate.init();
        translate.setParam(QStringLiteral("moveXValue"), 1);
        translate.setParam(QStringLiteral("moveYValue"), 1);
        translate.setParam(QStringLiteral("interpolation"), 0);   // 最近邻
        translate.setParam(QStringLiteral("extensionType"), 0);    // 常量填充
        translate.setParam(QStringLiteral("extensionValue"), 0);
        translate.setParam(QStringLiteral("lockOutputImageSize"), true);
        translate.setInputData(0, makeImage(small));
        check(translate.execute(), QStringLiteral("图像平移：最近邻应成功"));
        const cv::Mat moved = readOut(translate);
        check(moved.size() == small.size()
                  && int(moved.at<uchar>(1, 1)) == 10
                  && int(moved.at<uchar>(0, 0)) == 0
                  && int(moved.at<uchar>(1, 0)) == 0,
              QStringLiteral("图像平移：(+1,+1) 最近邻真值不符（(0,0)→(1,1)，空位填 0）"));
    }

    // 6) 组合链：Mirror(水平垂直) → ImageInvert → ImageSub(5) → ImageDiv(2)，逐像素独立真值
    {
        cv::Mat src(4, 4, CV_8UC1);
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                src.at<uchar>(y, x) = uchar(2 * (y * 4 + x) + 10);   // 10,12,...,40
            }
        }
        MirrorNode mirror;
        mirror.init();
        mirror.setParam(QStringLiteral("mirrorOrientation"), 2);
        mirror.setInputData(0, makeImage(src));
        QVERIFY2(mirror.execute(), "组合链：镜像应成功");

        ImageInvertNode invert;
        invert.init();
        invert.setInputData(0, mirror.getOutputData(0));
        QVERIFY2(invert.execute(), "组合链：图像求反应成功");

        ImageSubNode sub;
        sub.init();
        sub.setParam(QStringLiteral("value"), 5.0);
        sub.setInputData(0, invert.getOutputData(0));
        QVERIFY2(sub.execute(), "组合链：图像减法应成功");

        ImageDivNode div;
        div.init();
        div.setParam(QStringLiteral("value"), 2.0);
        div.setInputData(0, sub.getOutputData(0));
        QVERIFY2(div.execute(), "组合链：图像除法应成功");

        const auto chainOut = div.getOutputData(0);
        QVERIFY(chainOut);
        const cv::Mat out = OpencvUtil::himageToMat(chainOut->getHImage());
        QCOMPARE(out.type(), CV_8UC1);
        QCOMPARE(out.cols, 4);
        QCOMPARE(out.rows, 4);
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                const int v = int(src.at<uchar>(3 - y, 3 - x));   // Mirror(2)
                const int expected = (255 - v - 5) / 2;           // Invert → Sub(5) → Div(2)
                const int got = int(out.at<uchar>(y, x));
                check(got == expected,
                      QStringLiteral("组合链像素(%1,%2) 期望 %3 实际 %4")
                          .arg(y).arg(x).arg(expected).arg(got));
            }
        }
    }

    QVERIFY2(failures.isEmpty(),
             qPrintable(QStringLiteral("预处理族契约失败 %1 项：\n%2")
                            .arg(failures.size())
                            .arg(failures.join(QStringLiteral("\n")))));
}

namespace {
/// 测试探针：绕过 setParam 的有限性归一/范围钳制，直接写入 m_params 与输入图像，
/// 用于验证 run(false) 自身的 NaN/Inf 防御守卫（例如参数订阅解析等内部写入路径）。
template <typename NodeT>
struct RawParamAccessNode : NodeT
{
    void setRawParam(const QString &name, const QVariant &value)
    {
        this->m_params[name] = value;
    }
    void setRawInputImage(const QSharedPointer<DataObject> &image)
    {
        this->m_inputImage = image->getHImage();
    }
    void clearRawInputImage()
    {
        this->m_inputImage.Clear();
    }
};
} // namespace

// OP-054 测量/几何族纵切：退化几何与非有限订阅数据必须显式失败并给原因、
// 早退/失败轮不得把上一轮读数留在结果字段、无结果不得发布 Measure/XLD、
// 合法几何的独立真值、参数序列化往返与跨节点组合链。
void NodeExecuteSmokeTest::measurementFamilyFailuresAndChain()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    auto makeMeasure = [](const QString &type, const QPointF &p1, const QPointF &p2,
                          double value) {
        MeasureResult measure;
        measure.type = type;
        measure.valid = true;
        measure.value = value;
        measure.point1 = p1;
        measure.point2 = p2;
        auto data = QSharedPointer<DataObject>::create();
        data->setMeasureResult(measure);
        return data;
    };
    auto numberArray = [](const QVector<double> &values) {
        return QSharedPointer<DataObject>::create(DataObject::DataType::Array,
                                                  QVariant::fromValue(values));
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };
    const auto image = makeImage(cv::Mat(64, 64, CV_8UC1, cv::Scalar(128)));
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    // 1) 退化几何：不得把端点距离/零半径当成成功测量
    {
        PointLineDistanceNode node;
        node.init();
        node.setInputData(0, image);
        node.setParam(QStringLiteral("lRow2"), 50.0);
        node.setParam(QStringLiteral("lCol2"), 50.0);
        check(!node.execute(), QStringLiteral("点线距离：直线两端点重合必须失败"));
        check(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("点线距离：退化直线必须写 lastError"));
        check(!node.getOutputData(1), QStringLiteral("点线距离：失败轮不得发布结果"));
    }
    {
        PointCircleDistanceNode node;
        node.init();
        node.setInputData(0, image);
        node.setParam(QStringLiteral("radius"), 0.0);
        check(!node.execute(), QStringLiteral("点圆距离：半径 0 必须失败"));
        check(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("点圆距离：半径 0 必须写 lastError"));
        check(!node.getOutputData(1), QStringLiteral("点圆距离：失败轮不得发布结果"));
    }
    {
        DistanceMeasureNode node;
        node.init();
        node.setInputData(0, image);
        node.setParam(QStringLiteral("p2Row"), 100.0);
        node.setParam(QStringLiteral("p2Col"), 100.0);
        check(!node.execute(), QStringLiteral("两点距离：两点重合时角度无定义，必须失败"));
        check(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("两点距离：重合点必须写 lastError"));
        check(!node.getOutputData(1), QStringLiteral("两点距离：失败轮不得发布结果"));
    }

    // 2) 失败/早退轮不得残留上一轮读数
    {
        DistanceMeasureNode node;
        node.init();
        node.setInputData(0, image);
        check(node.execute(), QStringLiteral("两点距离：合法两点必须成功"));
        check(qAbs(node.getParam(QStringLiteral("lineAngle")).toDouble() - 45.0) < 1e-9,
              QStringLiteral("两点距离：45° 真值不符，实际=%1")
                  .arg(node.getParam(QStringLiteral("lineAngle")).toDouble()));
        // 下一轮没有图像：基类在 run() 之前判失败，结果字段只能靠 process() 复位
        node.setInputData(0, QSharedPointer<DataObject>());
        check(!node.execute(), QStringLiteral("两点距离：缺图轮必须失败"));
        check(node.getParam(QStringLiteral("lineAngle")).toDouble() == 0.0,
              QStringLiteral("两点距离：失败轮残留上一轮角度=%1")
                  .arg(node.getParam(QStringLiteral("lineAngle")).toDouble()));
    }
    {
        DistanceNode node;
        node.init();
        node.setInputData(0, image);
        check(node.execute(), QStringLiteral("距离：合法图像必须成功"));
        check(node.getParam(QStringLiteral("distancePixel")).toDouble() > 0.0,
              QStringLiteral("距离：成功轮应写像素距离"));
        ChannelMergeNode merge;
        merge.init();
        merge.setInputData(0, makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(50))));
        merge.setInputData(1, makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(60))));
        check(merge.execute(), QStringLiteral("距离：2 通道合成图应成功"));
        node.setInputData(0, merge.getOutputData(0));
        check(!node.execute(), QStringLiteral("距离：2 通道图无法转换为矩阵必须失败"));
        check(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("距离：转换失败必须写 lastError"));
        check(node.getParam(QStringLiteral("distancePixel")).toDouble() == 0.0,
              QStringLiteral("距离：失败轮残留上一轮像素距离=%1")
                  .arg(node.getParam(QStringLiteral("distancePixel")).toDouble()));
        check(!node.getOutputData(1), QStringLiteral("距离：失败轮不得发布结果"));
    }
    // 直接调 run()（无图像早退路径）：不得安静返回
    {
        PointLineDistanceNode node;
        node.init();
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("点线距离：无图像早退必须判红"));
        check(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("点线距离：无图像早退必须写 lastError"));
        check(!node.getOutputData(1), QStringLiteral("点线距离：早退不得发布结果"));

        DistanceMeasureNode node2;
        node2.init();
        node2.run(false);
        check(!node2.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("两点距离：无图像早退必须判红"));
        check(!node2.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("两点距离：无图像早退必须写 lastError"));
    }

    // 3) 无测量结果：不得发布 0 值成功结果，必须判红并给原因
    {
        AngleMeasureNode node;
        node.init();
        node.setInputData(0, image);
        check(!node.execute(), QStringLiteral("角度测量：无边缘必须失败，不得发布 0° 成功结果"));
        check(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("角度测量：失败必须写 lastError"));
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("角度测量：失败轮 moduleStatus 必须为 false"));
        check(!node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("角度测量：失败轮不得发布 Measure/XLD"));
    }
    {
        CaliperMeasureNode node;
        node.init();
        node.setInputData(0, image);
        check(!node.execute(), QStringLiteral("卡尺测量：无边缘点必须失败，不得发布 0 点成功结果"));
        check(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("卡尺测量：失败必须写 lastError"));
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("卡尺测量：失败轮 moduleStatus 必须为 false"));
        check(!node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("卡尺测量：失败轮不得发布 Measure/XLD"));
    }
    {
        FitLineNode node;
        node.init();
        node.setParam(QStringLiteral("minGray"), 200);
        node.setParam(QStringLiteral("maxGray"), 255);
        node.setInputData(0, image);
        check(!node.execute(), QStringLiteral("直线拟合：无轮廓必须失败"));
        check(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("直线拟合：失败必须写 lastError"));
        check(!node.getOutputData(1), QStringLiteral("直线拟合：失败轮不得发布测量结果"));
    }
    {
        FitCircleNode node;
        node.init();
        node.setParam(QStringLiteral("minGray"), 200);
        node.setParam(QStringLiteral("maxGray"), 255);
        node.setInputData(0, image);
        check(!node.execute(), QStringLiteral("圆拟合：无轮廓必须失败"));
        check(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("圆拟合：失败必须写 lastError"));
        check(!node.getOutputData(1), QStringLiteral("圆拟合：失败轮不得发布测量结果"));
    }

    {
        FindLineNode node;
        node.init();
        node.setInputData(0, image);
        check(!node.execute(),
              QStringLiteral("线段查找：无边缘必须失败，不得发布空直线成功结果"));
        check(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("线段查找：无结果必须写 lastError"));
        check(!node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("线段查找：失败轮不得发布 Measure/XLD"));
    }
    {
        FindLineNode node;
        node.init();
        node.setInputData(0, image);
        node.setParam(QStringLiteral("row2"), 100.0);
        node.setParam(QStringLiteral("col2"), 100.0);
        check(!node.execute(), QStringLiteral("线段查找：搜索线两端点重合必须失败"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("重合")),
              QStringLiteral("线段查找：退化搜索线原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
    }
    {
        FindCircleNode node;
        node.init();
        node.setInputData(0, image);
        check(!node.execute(),
              QStringLiteral("圆查找：无边缘必须失败，不得发布空圆成功结果"));
        check(!node.getParam(QStringLiteral("lastError")).toString().trimmed().isEmpty(),
              QStringLiteral("圆查找：无结果必须写 lastError"));
        check(!node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("圆查找：失败轮不得发布 Measure/XLD"));
    }
    {
        FindCircleNode node;
        node.init();
        node.setInputData(0, image);
        node.setParam(QStringLiteral("radius"), 0.0);
        check(!node.execute(), QStringLiteral("圆查找：搜索半径 0 必须失败"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("半径")),
              QStringLiteral("圆查找：半径 0 原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
    }

    // 4) 订阅到非有限几何：NaN/Inf 不得穿过端点/半径校验
    {
        LineLineMeasureNode node;
        node.init();
        node.setParam(QStringLiteral("sourceMode"), 0);
        node.setInputData(LineLineMeasureNode::kLine1Slot,
                          makeMeasure(QStringLiteral("line"), QPointF(nan, 0), QPointF(100, 0), 0));
        node.setInputData(LineLineMeasureNode::kLine2Slot,
                          makeMeasure(QStringLiteral("line"), QPointF(0, 50), QPointF(100, 50), 0));
        node.setInputBinding(LineLineMeasureNode::kLine1Slot, 42, 0);
        node.setInputBinding(LineLineMeasureNode::kLine2Slot, 42, 0);
        check(!node.execute(), QStringLiteral("线线测量：非有限端点必须失败"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("非有限")),
              QStringLiteral("线线测量：非有限端点原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
    }
    {
        LineCircleMeasureNode node;
        node.init();
        node.setParam(QStringLiteral("sourceMode"), 0);
        node.setInputData(LineCircleMeasureNode::kLineSlot,
                          makeMeasure(QStringLiteral("line"), QPointF(0, 0), QPointF(100, 0), 0));
        node.setInputData(LineCircleMeasureNode::kCircleSlot,
                          makeMeasure(QStringLiteral("circle"), QPointF(50, 30), QPointF(), inf));
        node.setInputBinding(LineCircleMeasureNode::kLineSlot, 42, 0);
        node.setInputBinding(LineCircleMeasureNode::kCircleSlot, 43, 0);
        check(!node.execute(), QStringLiteral("线圆测量：无限大半径必须失败"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("非有限")),
              QStringLiteral("线圆测量：非有限半径原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));

        LineCircleMeasureNode lineNode;
        lineNode.init();
        lineNode.setParam(QStringLiteral("sourceMode"), 0);
        lineNode.setInputData(LineCircleMeasureNode::kLineSlot,
                              makeMeasure(QStringLiteral("line"), QPointF(0, 0),
                                          QPointF(nan, 0), 0));
        lineNode.setInputData(LineCircleMeasureNode::kCircleSlot,
                              makeMeasure(QStringLiteral("circle"), QPointF(50, 30),
                                          QPointF(), 50));
        lineNode.setInputBinding(LineCircleMeasureNode::kLineSlot, 42, 0);
        lineNode.setInputBinding(LineCircleMeasureNode::kCircleSlot, 43, 0);
        check(!lineNode.execute(), QStringLiteral("线圆测量：非有限直线端点必须失败"));
        check(lineNode.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("非有限")),
              QStringLiteral("线圆测量：非有限直线端点原因不可读=%1")
                  .arg(lineNode.getParam(QStringLiteral("lastError")).toString()));
    }
    {
        CircleCircleMeasureNode node;
        node.init();
        node.setParam(QStringLiteral("sourceMode"), 0);
        node.setInputData(CircleCircleMeasureNode::kCircle1Slot,
                          makeMeasure(QStringLiteral("circle"), QPointF(nan, 150), QPointF(), 80));
        node.setInputData(CircleCircleMeasureNode::kCircle2Slot,
                          makeMeasure(QStringLiteral("circle"), QPointF(260, 150), QPointF(), 80));
        node.setInputBinding(CircleCircleMeasureNode::kCircle1Slot, 42, 0);
        node.setInputBinding(CircleCircleMeasureNode::kCircle2Slot, 43, 0);
        check(!node.execute(), QStringLiteral("圆圆测量：非有限圆心必须失败"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("非有限")),
              QStringLiteral("圆圆测量：非有限圆心原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
    }

    // 4b) 绕过 setParam 钳制直接进入 run() 的 NaN/Inf/溢出参数：必须显式失败且不发布结果
    {
        RawParamAccessNode<PointLineDistanceNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("pRow"), QVariant(nan));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("点线距离：NaN 参数不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("有限数")),
              QStringLiteral("点线距离：NaN 参数原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1), QStringLiteral("点线距离：NaN 参数不得发布结果"));
    }
    {
        RawParamAccessNode<PointLineDistanceNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("lRow2"), QVariant(inf));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("点线距离：Inf 端点不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("有限数")),
              QStringLiteral("点线距离：Inf 端点原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1), QStringLiteral("点线距离：Inf 端点不得发布结果"));
    }
    {
        // 有限但极端坐标在减法/乘法中溢出为 Inf/NaN，同样不得发布成功结果
        RawParamAccessNode<PointLineDistanceNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("lRow1"), QVariant(-1e308));
        node.setRawParam(QStringLiteral("lRow2"), QVariant(1e308));
        node.setRawParam(QStringLiteral("lCol1"), QVariant(0.0));
        node.setRawParam(QStringLiteral("lCol2"), QVariant(0.0));
        node.setRawParam(QStringLiteral("pRow"), QVariant(50.0));
        node.setRawParam(QStringLiteral("pCol"), QVariant(100.0));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("点线距离：计算溢出不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("不是有限数")),
              QStringLiteral("点线距离：溢出原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1), QStringLiteral("点线距离：溢出不得发布结果"));
    }
    {
        RawParamAccessNode<PointCircleDistanceNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("radius"), QVariant(inf));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("点圆距离：Inf 半径不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("有限数")),
              QStringLiteral("点圆距离：Inf 半径原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1), QStringLiteral("点圆距离：Inf 半径不得发布结果"));
    }
    {
        RawParamAccessNode<PointCircleDistanceNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("pRow"), QVariant(nan));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("点圆距离：NaN 坐标不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("有限数")),
              QStringLiteral("点圆距离：NaN 坐标原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1), QStringLiteral("点圆距离：NaN 坐标不得发布结果"));
    }
    {
        RawParamAccessNode<PointCircleDistanceNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("pRow"), QVariant(1e308));
        node.setRawParam(QStringLiteral("cRow"), QVariant(-1e308));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("点圆距离：计算溢出不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("不是有限数")),
              QStringLiteral("点圆距离：溢出原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1), QStringLiteral("点圆距离：溢出不得发布结果"));
    }
    {
        RawParamAccessNode<DistanceMeasureNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("p1Row"), QVariant(nan));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("两点距离：NaN 坐标不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("有限数")),
              QStringLiteral("两点距离：NaN 坐标原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1), QStringLiteral("两点距离：NaN 坐标不得发布结果"));
    }
    {
        RawParamAccessNode<DistanceMeasureNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("p1Row"), QVariant(-1e308));
        node.setRawParam(QStringLiteral("p2Row"), QVariant(1e308));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("两点距离：计算溢出不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("不是有限数")),
              QStringLiteral("两点距离：溢出原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1), QStringLiteral("两点距离：溢出不得发布结果"));
    }
    {
        RawParamAccessNode<FindLineNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("row1"), QVariant(nan));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("线段查找：NaN 搜索线参数不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("有限数")),
              QStringLiteral("线段查找：NaN 参数原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("线段查找：NaN 参数不得发布 Measure/XLD"));
    }
    {
        RawParamAccessNode<FindLineNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("col2"), QVariant(inf));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("线段查找：Inf 搜索线参数不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("有限数")),
              QStringLiteral("线段查找：Inf 参数原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("线段查找：Inf 参数不得发布 Measure/XLD"));
    }
    {
        RawParamAccessNode<FindCircleNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("radius"), QVariant(inf));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("圆查找：Inf 半径不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("有限数")),
              QStringLiteral("圆查找：Inf 半径原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("圆查找：Inf 半径不得发布 Measure/XLD"));
    }
    {
        RawParamAccessNode<FindCircleNode> node;
        node.init();
        node.setRawInputImage(image);
        node.setRawParam(QStringLiteral("row"), QVariant(nan));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("圆查找：NaN 圆心不得判成功"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("有限数")),
              QStringLiteral("圆查找：NaN 圆心原因不可读=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(!node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("圆查找：NaN 圆心不得发布 Measure/XLD"));
    }

    // 5) 合法几何独立真值（不是"跑成功就算对"）
    {
        PointLineDistanceNode node;
        node.init();
        node.setInputData(0, image);
        node.setParam(QStringLiteral("lRow1"), 50.0);
        node.setParam(QStringLiteral("lCol1"), 50.0);
        node.setParam(QStringLiteral("lRow2"), 50.0);
        node.setParam(QStringLiteral("lCol2"), 150.0);
        node.setParam(QStringLiteral("pRow"), 100.0);
        node.setParam(QStringLiteral("pCol"), 100.0);
        check(node.execute(), QStringLiteral("点线距离：合法直线应成功"));
        const auto out = node.getOutputData(1);
        check(out && out->hasMeasureResult(), QStringLiteral("点线距离：成功轮应发布测量结果"));
        if (out && out->hasMeasureResult()) {
            check(qAbs(out->getMeasureResult().value - 50.0) < 1e-9,
                  QStringLiteral("点线距离：点到 y=50 直线真值 50，实际=%1")
                      .arg(out->getMeasureResult().value));
        }
    }
    {
        PointCircleDistanceNode node;
        node.init();
        node.setInputData(0, image);
        node.setParam(QStringLiteral("pRow"), 100.0);
        node.setParam(QStringLiteral("pCol"), 100.0);
        node.setParam(QStringLiteral("cRow"), 150.0);
        node.setParam(QStringLiteral("cCol"), 150.0);
        node.setParam(QStringLiteral("radius"), 40.0);
        check(node.execute(), QStringLiteral("点圆距离：合法圆应成功"));
        const auto out = node.getOutputData(1);
        check(out && out->hasMeasureResult(), QStringLiteral("点圆距离：成功轮应发布测量结果"));
        if (out && out->hasMeasureResult()) {
            const double expected = std::sqrt(5000.0) - 40.0;
            check(qAbs(out->getMeasureResult().value - expected) < 1e-9,
                  QStringLiteral("点圆距离：真值 %1，实际=%2")
                      .arg(expected).arg(out->getMeasureResult().value));
        }
    }
    {
        DistanceNode node;
        node.init();
        node.setInputData(0, image);
        check(node.execute(), QStringLiteral("距离：64x64 对角线应成功"));
        check(qAbs(node.getParam(QStringLiteral("distancePixel")).toDouble()
                   - std::hypot(32.0, 32.0)) < 1e-9,
              QStringLiteral("距离：图像对角两点真值 %1，实际=%2")
                  .arg(std::hypot(32.0, 32.0))
                  .arg(node.getParam(QStringLiteral("distancePixel")).toDouble()));
    }

    // 6) 参数序列化往返：恢复后配置与结果一致
    {
        DistanceMeasureNode node;
        node.init();
        node.setParam(QStringLiteral("p1Row"), 10.0);
        node.setParam(QStringLiteral("p1Col"), 20.0);
        node.setParam(QStringLiteral("p2Row"), 110.0);
        node.setParam(QStringLiteral("p2Col"), 120.0);
        DistanceMeasureNode reloaded;
        reloaded.init();
        reloaded.fromJson(node.toJson());
        check(reloaded.getParam(QStringLiteral("p2Row")).toDouble() == 110.0
                  && reloaded.getParam(QStringLiteral("p2Col")).toDouble() == 120.0,
              QStringLiteral("两点距离：序列化往返参数不一致"));
        reloaded.setInputData(0, image);
        check(reloaded.execute(), QStringLiteral("两点距离：往返后应可执行"));
        check(qAbs(reloaded.getParam(QStringLiteral("lineAngle")).toDouble() - 45.0) < 1e-9,
              QStringLiteral("两点距离：往返后角度真值不符"));
    }

    // 7) 组合链：直线拟合(订阅坐标) → 线圆测量，独立真值距离 80
    {
        OpencvFitLineNode fit;
        fit.init();
        fit.setParam(QStringLiteral("minPoints"), 5);
        fit.setParam(QStringLiteral("inputMode"), 1);   // 按坐标
        QVector<double> xs;
        QVector<double> ys;
        for (int i = 0; i < 40; ++i) {
            xs.append(i * 2.0);
            ys.append(100.0);   // 水平直线 y=100
        }
        fit.setInputData(OpencvFitLineNode::kPointXSlot, numberArray(xs));
        fit.setInputData(OpencvFitLineNode::kPointYSlot, numberArray(ys));
        fit.setInputBinding(OpencvFitLineNode::kPointXSlot, 42, 0);
        fit.setInputBinding(OpencvFitLineNode::kPointYSlot, 42, 0);
        check(fit.execute(), QStringLiteral("组合链：坐标订阅直线拟合应成功"));
        const auto fitOut = fit.getOutputData(0);
        check(fitOut && fitOut->hasMeasureResult(),
              QStringLiteral("组合链：直线拟合应发布 line 结果"));
        if (fitOut && fitOut->hasMeasureResult()) {
            LineCircleMeasureNode node;
            node.init();
            node.setParam(QStringLiteral("sourceMode"), 0);
            node.setInputData(LineCircleMeasureNode::kLineSlot, fitOut);
            node.setInputData(LineCircleMeasureNode::kCircleSlot,
                              makeMeasure(QStringLiteral("circle"), QPointF(200, 180),
                                          QPointF(), 60));
            node.setInputBinding(LineCircleMeasureNode::kLineSlot, 42, 0);
            node.setInputBinding(LineCircleMeasureNode::kCircleSlot, 43, 0);
            check(node.execute(), QStringLiteral("组合链：线圆测量应成功"));
            check(qAbs(node.getParam(QStringLiteral("distance")).toDouble() - 80.0) < 1e-6,
                  QStringLiteral("组合链：圆心(200,180) 到 y=100 直线真值 80，实际=%1")
                      .arg(node.getParam(QStringLiteral("distance")).toDouble()));
        }
    }

    QVERIFY2(failures.isEmpty(),
             qPrintable(QStringLiteral("测量/几何族契约失败 %1 项：\n%2")
                            .arg(failures.size())
                            .arg(failures.join(QStringLiteral("\n")))));
}

// S3 复核：只 setData(QString) 不 setType 的数据型节点，输出不能再停在 Unknown。
void NodeExecuteSmokeTest::dataObjectInfersStringType()
{
    DataObject obj;
    QCOMPARE(obj.getType(), DataObject::DataType::Unknown);
    obj.setData(QStringLiteral("HELLO"));
    QCOMPARE(obj.getType(), DataObject::DataType::String);

    DataObject num;
    num.setData(42.5);
    QCOMPARE(num.getType(), DataObject::DataType::Number);

    DataObject explicitType;
    explicitType.setType(DataObject::DataType::Region);
    explicitType.setData(QStringLiteral("x"));
    QCOMPARE(explicitType.getType(), DataObject::DataType::Region);   // 显式类型优先
}

void NodeExecuteSmokeTest::spillBatchWritesJsonl()
{
    // r19 P1-1：写库失败时批次落 JSONL —— 逐行可解析、字段齐全、路径可预期
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = tmp.path() + QStringLiteral("/db/visionflow.db");

    QList<InspectionRecord> batch;
    InspectionRecord a;
    a.flowName = QStringLiteral("产线A");
    a.nodeName = QStringLiteral("检测(1)");
    a.passed = true;
    a.value = QStringLiteral("OK\n第二行\"引号\"\\反斜杠");
    a.timestamp = QDateTime::fromString(QStringLiteral("2026-10-30T10:00:00.000"),
                                        Qt::ISODateWithMs);
    a.runId = QStringLiteral("产线A#7");
    a.roundId = 7;
    batch << a;
    InspectionRecord b;
    b.flowName = QStringLiteral("产线B");
    b.nodeName = QStringLiteral("(整轮汇总)");
    b.passed = false;
    b.value = QStringLiteral("NG");
    b.timestamp = a.timestamp;
    batch << b;
    // J 复核：落库失败兜底的记录 timestamp 多为无效值，ts 不能写成空串
    InspectionRecord c;
    c.flowName = QStringLiteral("产线C");
    c.nodeName = QStringLiteral("(无时间戳)");
    c.passed = true;
    c.value = QStringLiteral("OK");
    batch << c;

    QString written;
    QVERIFY2(FlowExecutor::spillBatchToDisk(dbPath, batch, &written),
             "落盘兜底失败：批次会被静默丢弃（P1-1 的核心）");
    QCOMPARE(written, FlowExecutor::spillFilePath(dbPath));
    QVERIFY(QFile::exists(written));

    QFile f(written);
    QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
    const QStringList lines =
        QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(int(lines.size()), 3);
    for (const QString &line : lines) {
        const QJsonObject obj = QJsonDocument::fromJson(line.toUtf8()).object();
        QVERIFY2(!obj.isEmpty(), qPrintable(QStringLiteral("不是合法 JSONL：%1").arg(line)));
        QVERIFY(obj.contains(QStringLiteral("ts")));
        QVERIFY2(!obj.value(QStringLiteral("ts")).toString().isEmpty(),
                 "兜底记录的 ts 不得为空（否则无法按时刻重放）");
        QVERIFY(obj.contains(QStringLiteral("flow")));
        QVERIFY(obj.contains(QStringLiteral("node")));
        QVERIFY(obj.contains(QStringLiteral("passed")));
        QVERIFY(obj.contains(QStringLiteral("value")));
    }
    const QJsonObject first = QJsonDocument::fromJson(lines.first().toUtf8()).object();
    QCOMPARE(first.value(QStringLiteral("value")).toString(), a.value);
    QCOMPARE(first.value(QStringLiteral("flow")).toString(), a.flowName);
    QCOMPARE(first.value(QStringLiteral("runId")).toString(), a.runId);
    QCOMPARE(first.value(QStringLiteral("roundId")).toInt(), 7);
    // 手工/无轮次记录不得在兜底文件里获得默认身份；重放侧应按“字段缺失→NULL”处理。
    for (int index = 1; index < lines.size(); ++index) {
        const QJsonObject object =
            QJsonDocument::fromJson(lines.at(index).toUtf8()).object();
        QVERIFY(!object.contains(QStringLiteral("runId")));
        QVERIFY(!object.contains(QStringLiteral("roundId")));
    }

    QVERIFY(FlowExecutor::spillBatchToDisk(dbPath, QList<InspectionRecord>(), nullptr));
}

// OP-054 OpenCV 日常算法纵切（遵循 VisionIntegrationPolicy：日常算法只测/只改 OpenCV 节点）：
// 统计/阈值/自适应/形态学/边缘/角点/Blob/旋转独立真值、失败清场与阈值→统计组合链。
void NodeExecuteSmokeTest::openCvRegionAndRotateFamilyFailuresAndChain()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    auto imageOf = [](HalconNode &node, int port = 0) {
        auto obj = node.getOutputData(port);
        if (!obj)
            return cv::Mat();
        const HalconCpp::HImage img = obj->getHImage();
        return img.IsInitialized() ? OpencvUtil::himageToMat(img) : cv::Mat();
    };
    auto numberAt = [](HalconNode &node, int port) {
        auto obj = node.getOutputData(port);
        return obj ? obj->getData().toDouble()
                   : std::numeric_limits<double>::quiet_NaN();
    };
    auto makeFourChannel = [&makeImage](int w, int h) {
        ChannelMergeNode merge;
        merge.init();
        for (int i = 0; i < 4; ++i)
            merge.setInputData(i, makeImage(cv::Mat(h, w, CV_8UC1, cv::Scalar(30 + i * 20))));
        return merge.execute() ? merge.getOutputData(0) : QSharedPointer<DataObject>();
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };
    const double nan = std::numeric_limits<double>::quiet_NaN();

    // 1) OpencvPixelStats：min/max/mean 真值，4 通道失败清读数与输出
    {
        cv::Mat grid(4, 4, CV_8UC1);
        for (int r = 0; r < grid.rows; ++r)
            for (int c = 0; c < grid.cols; ++c)
                grid.at<uchar>(r, c) = static_cast<uchar>(r * 4 + c);
        OpencvPixelStatsNode stats;
        stats.init();
        stats.setInputData(0, makeImage(grid));
        check(stats.execute(), QStringLiteral("灰度统计(OpenCV)：合法输入应成功"));
        check(qAbs(numberAt(stats, 1) - 0.0) < 1e-9
                  && qAbs(numberAt(stats, 2) - 15.0) < 1e-9
                  && qAbs(numberAt(stats, 3) - 7.5) < 1e-9,
              QStringLiteral("灰度统计(OpenCV)：min/max/mean 真值应为 (0,15,7.5)，实际=(%1,%2,%3)")
                  .arg(numberAt(stats, 1)).arg(numberAt(stats, 2)).arg(numberAt(stats, 3)));
        stats.setInputData(0, makeFourChannel(8, 8));
        check(!stats.execute(), QStringLiteral("灰度统计(OpenCV)：4 通道必须失败"));
        check(stats.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("通道")),
              QStringLiteral("灰度统计(OpenCV)：4 通道必须写可读原因，实际=%1")
                  .arg(stats.getParam(QStringLiteral("lastError")).toString()));
        check(qAbs(stats.getParam(QStringLiteral("minGray")).toDouble()) < 1e-9
                  && qAbs(stats.getParam(QStringLiteral("maxGray")).toDouble()) < 1e-9
                  && qAbs(stats.getParam(QStringLiteral("meanGray")).toDouble()) < 1e-9
                  && !stats.getOutputData(0) && !stats.getOutputData(1)
                  && !stats.getOutputData(2) && !stats.getOutputData(3),
              QStringLiteral("灰度统计(OpenCV)：失败轮不得残留上一轮读数/输出"));
    }

    // 2) OpencvThreshold：硬阈值区间/反向/自动 OTSU 真值，16 位失败清读数
    {
        cv::Mat src(8, 8, CV_8UC1, cv::Scalar(50));
        src.colRange(4, 8).setTo(cv::Scalar(120));
        OpencvThresholdNode node;
        node.init();
        node.setParam(QStringLiteral("binaryType"), 0);
        node.setParam(QStringLiteral("lowThreshold"), 100);
        node.setParam(QStringLiteral("highThreshold"), 150);
        node.setInputData(0, makeImage(src));
        check(node.execute(), QStringLiteral("二值化(OpenCV)：硬阈值应成功"));
        cv::Mat out = imageOf(node);
        check(out.size() == src.size() && cv::countNonZero(out) == 32
                  && out.at<uchar>(0, 0) == 0 && out.at<uchar>(0, 7) == 255,
              QStringLiteral("二值化(OpenCV)：硬阈值区间真值不符"));
        check(qAbs(node.getParam(QStringLiteral("foregroundPixels")).toDouble() - 32.0) < 1e-9
                  && qAbs(numberAt(node, 2) - 32.0) < 1e-9,
              QStringLiteral("二值化(OpenCV)：前景像素数应为 32"));
        node.setParam(QStringLiteral("lowThreshold"), 120);
        node.setParam(QStringLiteral("highThreshold"), 100);
        check(node.execute(), QStringLiteral("二值化(OpenCV)：反向硬阈值应成功"));
        out = imageOf(node);
        check(cv::countNonZero(out) == 32 && out.at<uchar>(0, 0) == 255
                  && out.at<uchar>(0, 7) == 0,
              QStringLiteral("二值化(OpenCV)：反向硬阈值真值不符"));
        node.setParam(QStringLiteral("binaryType"), 4);
        check(node.execute(), QStringLiteral("二值化(OpenCV)：自动 OTSU 应成功"));
        out = imageOf(node);
        check(cv::countNonZero(out) == 32 && out.at<uchar>(0, 0) == 0
                  && out.at<uchar>(0, 7) == 255,
              QStringLiteral("二值化(OpenCV)：OTSU 真值不符"));
        node.setInputData(0, makeImage(cv::Mat(8, 8, CV_16UC1, cv::Scalar(1000))));
        check(!node.execute(), QStringLiteral("二值化(OpenCV)：16 位输入必须失败"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("8 位")),
              QStringLiteral("二值化(OpenCV)：16 位拒绝原因应说明只支持 8 位"));
        check(qAbs(node.getParam(QStringLiteral("foregroundPixels")).toDouble()) < 1e-9
                  && !node.getOutputData(0) && !node.getOutputData(1)
                  && !node.getOutputData(2),
              QStringLiteral("二值化(OpenCV)：失败轮不得残留前景像素数/输出"));
    }

    // 3) OpencvAdaptiveThreshold：暗方块 9 像素真值，4 通道/16 位失败清读数
    {
        cv::Mat src(15, 15, CV_8UC1, cv::Scalar(200));
        cv::rectangle(src, cv::Rect(6, 6, 3, 3), cv::Scalar(0), cv::FILLED);
        OpencvAdaptiveThresholdNode node;
        node.init();
        node.setParam(QStringLiteral("direction"), 0);
        node.setParam(QStringLiteral("blockSize"), 9);
        node.setParam(QStringLiteral("offset"), 5);
        node.setInputData(0, makeImage(src));
        check(node.execute(), QStringLiteral("自适应阈值：合法输入应成功"));
        const cv::Mat bin = imageOf(node, 1);
        check(bin.size() == src.size() && cv::countNonZero(bin) == 9
                  && bin.at<uchar>(6, 6) == 255 && bin.at<uchar>(0, 0) == 0,
              QStringLiteral("自适应阈值：暗方块真值 9 像素不符，实际=%1")
                  .arg(cv::countNonZero(bin)));
        check(qAbs(numberAt(node, 2) - 9.0) < 1e-9
                  && qAbs(node.getParam(QStringLiteral("foregroundPixels")).toDouble() - 9.0) < 1e-9,
              QStringLiteral("自适应阈值：前景像素数应为 9"));
        node.setInputData(0, makeFourChannel(15, 15));
        check(!node.execute(), QStringLiteral("自适应阈值：4 通道必须失败"));
        check(node.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("通道")),
              QStringLiteral("自适应阈值：4 通道必须写可读原因"));
        check(qAbs(node.getParam(QStringLiteral("foregroundPixels")).toDouble()) < 1e-9
                  && !node.getOutputData(0) && !node.getOutputData(1)
                  && !node.getOutputData(2),
              QStringLiteral("自适应阈值：失败轮不得残留前景像素数/输出"));
        node.setInputData(0, makeImage(cv::Mat(15, 15, CV_16UC1, cv::Scalar(1000))));
        check(!node.execute()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("8 位"))
                  && qAbs(node.getParam(QStringLiteral("foregroundPixels")).toDouble()) < 1e-9,
              QStringLiteral("自适应阈值：16 位必须失败、写 8 位原因并清读数"));
    }

    // 4) OpencvMorph：3x3 膨胀 9 像素/腐蚀归零/迭代 0 保持原图
    {
        cv::Mat single(5, 5, CV_8UC1, cv::Scalar(0));
        single.at<uchar>(2, 2) = 255;
        OpencvMorphNode morph;
        morph.init();
        morph.setParam(QStringLiteral("morphType"), 0);
        morph.setParam(QStringLiteral("morphShape"), 0);
        morph.setParam(QStringLiteral("kernelWidth"), 3);
        morph.setParam(QStringLiteral("kernelHeight"), 3);
        morph.setParam(QStringLiteral("iterations"), 1);
        morph.setInputData(0, makeImage(single));
        check(morph.execute(), QStringLiteral("形态学(OpenCV) 膨胀：应成功"));
        cv::Mat out = imageOf(morph);
        check(out.size() == single.size() && cv::countNonZero(out) == 9
                  && out.at<uchar>(1, 1) == 255,
              QStringLiteral("形态学(OpenCV) 膨胀：3x3 真值应为 9 像素"));
        morph.setParam(QStringLiteral("morphType"), 1);
        check(morph.execute() && cv::countNonZero(imageOf(morph)) == 0,
              QStringLiteral("形态学(OpenCV) 腐蚀：单像素应归零"));
        morph.setParam(QStringLiteral("iterations"), 0);
        check(morph.execute() && cv::countNonZero(imageOf(morph)) == 1,
              QStringLiteral("形态学(OpenCV)：迭代 0 应保持原图"));
    }

    // 5) OpencvEdge 与 Corner：合成图形真值、16 位/4 通道失败
    {
        cv::Mat src(15, 15, CV_8UC1, cv::Scalar(0));
        cv::rectangle(src, cv::Rect(4, 4, 7, 7), cv::Scalar(255), cv::FILLED);
        OpencvEdgeNode edge;
        edge.init();
        edge.setInputData(0, makeImage(src));
        check(edge.execute(), QStringLiteral("边缘检测(OpenCV)：合法输入应成功"));
        const cv::Mat edges = imageOf(edge, 1);
        check(edges.size() == src.size() && cv::countNonZero(edges) > 0
                  && qAbs(numberAt(edge, 2) - double(cv::countNonZero(edges))) < 1e-9
                  && qAbs(edge.getParam(QStringLiteral("edgePixels")).toDouble()
                          - double(cv::countNonZero(edges))) < 1e-9,
              QStringLiteral("边缘检测(OpenCV)：边缘像素数与图不一致"));
        edge.setInputData(0, makeImage(cv::Mat(15, 15, CV_16UC1, cv::Scalar(1000))));
        check(!edge.execute()
                  && edge.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("8 位"))
                  && qAbs(edge.getParam(QStringLiteral("edgePixels")).toDouble()) < 1e-9
                  && !edge.getOutputData(0) && !edge.getOutputData(1)
                  && !edge.getOutputData(2),
              QStringLiteral("边缘检测(OpenCV)：16 位必须失败、写 8 位原因并清读数/输出"));

        cv::Mat cornersImg(32, 32, CV_8UC1, cv::Scalar(255));
        cv::rectangle(cornersImg, cv::Rect(8, 8, 16, 4), cv::Scalar(0), cv::FILLED);
        cv::rectangle(cornersImg, cv::Rect(8, 8, 4, 16), cv::Scalar(0), cv::FILLED);
        CornerNode corner;
        corner.init();
        corner.setInputData(0, makeImage(cornersImg));
        check(corner.execute(), QStringLiteral("角点检测：合法输入应成功"));
        const auto cornerObj = corner.getOutputData(2);
        const QString cornerText = cornerObj ? cornerObj->getData().toString() : QString();
        check(cornerText.contains(QStringLiteral("角点数: "))
                  && !cornerText.contains(QStringLiteral("角点数: 0")),
              QStringLiteral("角点检测：L 形应检出角点，实际=%1").arg(cornerText));
        corner.setInputData(0, makeImage(cv::Mat(32, 32, CV_16UC1, cv::Scalar(1000))));
        check(!corner.execute(), QStringLiteral("角点检测：16 位必须失败"));
        check(corner.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("8 位"))
                  && !corner.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !corner.getOutputData(0) && !corner.getOutputData(1)
                  && !corner.getOutputData(2),
              QStringLiteral("角点检测：16 位失败必须写原因且不残留输出"));
        corner.setInputData(0, makeFourChannel(32, 32));
        check(!corner.execute()
                  && corner.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("通道")),
              QStringLiteral("角点检测：4 通道必须写可读原因失败"));
    }

    // 6) OpencvBlob：双连通域真值/面积筛选/判 NG 保留结果/16 位失败清场
    {
        cv::Mat src(40, 40, CV_8UC1, cv::Scalar(0));
        cv::rectangle(src, cv::Rect(5, 5, 10, 10), cv::Scalar(255), cv::FILLED);
        cv::rectangle(src, cv::Rect(25, 25, 5, 5), cv::Scalar(255), cv::FILLED);
        OpencvBlobNode blob;
        blob.init();
        blob.setInputData(0, makeImage(src));
        check(blob.execute(), QStringLiteral("Blob分析(OpenCV)：合法输入应成功，原因=%1")
                                  .arg(blob.getParam(QStringLiteral("lastError")).toString()));
        check(blob.getParam(QStringLiteral("blobCount")).toInt() == 2
                  && qAbs(blob.getParam(QStringLiteral("totalBlobArea")).toDouble() - 125.0) < 1e-9
                  && qAbs(blob.getParam(QStringLiteral("minBlobArea")).toDouble() - 25.0) < 1e-9
                  && qAbs(blob.getParam(QStringLiteral("maxBlobArea")).toDouble() - 100.0) < 1e-9
                  && qAbs(blob.getParam(QStringLiteral("meanBlobArea")).toDouble() - 62.5) < 1e-9,
              QStringLiteral("Blob分析(OpenCV)：数量/面积统计真值不符"));
        check(qAbs(numberAt(blob, 2) - 2.0) < 1e-9 && qAbs(numberAt(blob, 3) - 100.0) < 1e-9
                  && blob.getParam(QStringLiteral("blobAreas")).toString() == QStringLiteral("100,25")
                  && blob.getParam(QStringLiteral("maxBlobWidth")).toInt() == 10
                  && blob.getParam(QStringLiteral("maxBlobHeight")).toInt() == 10,
              QStringLiteral("Blob分析(OpenCV)：端口/逐斑点数组/最大宽高真值不符"));
        const cv::Mat vis = imageOf(blob, 1);
        check(vis.size() == src.size() && cv::countNonZero(vis) == 125,
              QStringLiteral("Blob分析(OpenCV)：标记图应保留 125 个前景像素"));
        blob.setParam(QStringLiteral("minArea"), 50);
        check(blob.execute() && blob.getParam(QStringLiteral("blobCount")).toInt() == 1
                  && qAbs(blob.getParam(QStringLiteral("totalBlobArea")).toDouble() - 100.0) < 1e-9
                  && blob.getParam(QStringLiteral("blobAreas")).toString() == QStringLiteral("100"),
              QStringLiteral("Blob分析(OpenCV)：minArea=50 应只保留 100 像素区域"));
        blob.setParam(QStringLiteral("blobNumLimitEnable"), true);
        blob.setParam(QStringLiteral("blobNumLimitLow"), 2);
        blob.setParam(QStringLiteral("blobNumLimitHigh"), 5);
        check(!blob.execute(), QStringLiteral("Blob分析(OpenCV)：数量越限应判 NG"));
        check(blob.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("Blob 数量 1 超出"))
                  && !blob.getParam(QStringLiteral("moduleStatus")).toBool()
                  && blob.getOutputData(1) != nullptr
                  && qAbs(numberAt(blob, 2) - 1.0) < 1e-9
                  && qAbs(numberAt(blob, 3) - 100.0) < 1e-9,
              QStringLiteral("Blob分析(OpenCV)：判 NG 应写原因并保留标记图/数量/面积端口"));
        blob.setParam(QStringLiteral("blobNumLimitEnable"), false);
        blob.setParam(QStringLiteral("minArea"), 10);
        blob.setInputData(0, makeImage(cv::Mat(40, 40, CV_16UC1, cv::Scalar(1000))));
        check(!blob.execute()
                  && blob.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("8 位"))
                  && !blob.getParam(QStringLiteral("moduleStatus")).toBool()
                  && blob.getParam(QStringLiteral("blobCount")).toInt() == 0
                  && qAbs(blob.getParam(QStringLiteral("totalBlobArea")).toDouble()) < 1e-9
                  && qAbs(blob.getParam(QStringLiteral("meanBlobArea")).toDouble()) < 1e-9
                  && blob.getParam(QStringLiteral("blobAreas")).toString().isEmpty()
                  && !blob.getOutputData(0) && !blob.getOutputData(1)
                  && !blob.getOutputData(2) && !blob.getOutputData(3)
                  && !blob.getOutputData(4),
              QStringLiteral("Blob分析(OpenCV)：16 位失败必须写 8 位原因并清计数/面积/数组/输出"));

        // 掩膜作用域：白=参与、黑=忽略。左半掩膜只应计到左半 100 像素斑，
        // 全黑掩膜应无目标（与 allowedMask 工具层真值互补：这里是面积测量的节点级闭环）。
        // 读数先取到具名变量再拼消息：MSVC 实参求值顺序不定，不能在消息里读 execute() 之后的值。
        blob.setInputData(0, makeImage(src));
        blob.setParam(QStringLiteral("minArea"), 0);
        QImage halfMask(40, 40, QImage::Format_Grayscale8);
        halfMask.fill(0);
        for (int y = 0; y < 40; ++y)
            for (int x = 0; x < 20; ++x)
                halfMask.scanLine(y)[x] = 255;
        blob.setEditMask(halfMask);
        const bool halfOk = blob.execute();
        const int halfCount = blob.getParam(QStringLiteral("blobCount")).toInt();
        const double halfArea = blob.getParam(QStringLiteral("totalBlobArea")).toDouble();
        check(halfOk && halfCount == 1 && qAbs(halfArea - 100.0) < 1e-9,
              QStringLiteral("Blob分析(OpenCV)：半掩膜应只计白半的目标（1 个、100 像素），实际 执行=%1 数量=%2 面积=%3")
                  .arg(halfOk).arg(halfCount).arg(halfArea));
        QImage blackMask(40, 40, QImage::Format_Grayscale8);
        blackMask.fill(0);
        blob.setEditMask(blackMask);
        blob.setParam(QStringLiteral("okWhenNumIsZero"), true);   // 本腿只看"无目标"，不看无目标是否判 OK
        const bool blackOk = blob.execute();
        const int blackCount = blob.getParam(QStringLiteral("blobCount")).toInt();
        const double blackArea = blob.getParam(QStringLiteral("totalBlobArea")).toDouble();
        check(blackOk && blackCount == 0 && qAbs(blackArea) < 1e-9,
              QStringLiteral("Blob分析(OpenCV)：全黑掩膜应无目标，实际 执行=%1 数量=%2 面积=%3")
                  .arg(blackOk).arg(blackCount).arg(blackArea));
        blob.setParam(QStringLiteral("okWhenNumIsZero"), false);

        // 软阈值（相对）模式：直方图必须只统计掩膜内像素（同一 allowed 的另一消费点）。
        // 左半掩膜 ⇒ 允许区只有灰度 100，区间退化 ⇒ 按 >=100 硬阈值全为前景（255）；
        // 若直方图把右半 200 也算进来，左半会被判成背景（0）。右半被掩膜挡住恒为 0。
        {
            OpencvBlobNode softBlob;
            softBlob.init();
            cv::Mat levels(40, 40, CV_8UC1, cv::Scalar(100));
            levels.colRange(20, 40).setTo(cv::Scalar(200));
            softBlob.setInputData(0, makeImage(levels));
            softBlob.setParam(QStringLiteral("thresholdType"), 5);   // 软阈值（相对）
            softBlob.setParam(QStringLiteral("softLeftRatio"), 0);
            softBlob.setParam(QStringLiteral("softRightRatio"), 0);
            softBlob.setParam(QStringLiteral("softLowRatio"), 0);
            softBlob.setParam(QStringLiteral("softHighRatio"), 100);
            softBlob.setParam(QStringLiteral("okWhenNumIsZero"), true);
            softBlob.setEditMask(halfMask);
            const bool softOk = softBlob.execute();
            const int softCount = softBlob.getParam(QStringLiteral("blobCount")).toInt();
            const double softArea = softBlob.getParam(QStringLiteral("totalBlobArea")).toDouble();
            const double softCentroidCol =
                softBlob.getParam(QStringLiteral("maxBlobCentroidCol")).toDouble();
            check(softOk && softCount == 1 && qAbs(softArea - 800.0) < 1e-9
                      && qAbs(softCentroidCol - 9.5) < 1e-6,
                  QStringLiteral("Blob分析(OpenCV)：软阈值相对模式的直方图必须只统计掩膜内像素，"
                                 "实际 ok=%1 数量=%2 面积=%3 质心列=%4（应 1/800/9.5）")
                      .arg(softOk).arg(softCount).arg(softArea).arg(softCentroidCol));
            softBlob.clearEditMask();
        }
        blob.clearEditMask();
    }

    // 7) OpencvRotate：0° 保持、180° 最近邻像素位移真值、4 通道与 NaN 角度显式失败
    {
        cv::Mat src(5, 5, CV_8UC1, cv::Scalar(0));
        src.at<uchar>(1, 2) = 255;
        OpencvRotateNode rot;
        rot.init();
        rot.setParam(QStringLiteral("lockOutputImageSize"), true);
        rot.setInputData(0, makeImage(src));
        check(rot.execute(), QStringLiteral("图像旋转(OpenCV)：0° 应成功，原因=%1")
                                 .arg(rot.getParam(QStringLiteral("lastError")).toString()));
        cv::Mat out = imageOf(rot);
        check(out.size() == src.size() && cv::countNonZero(out) == 1
                  && out.at<uchar>(1, 2) > 200,
              QStringLiteral("图像旋转(OpenCV)：0° 应保持 (1,2) 单白点"));
        rot.setParam(QStringLiteral("rotateAngle"), 180.0);
        rot.setParam(QStringLiteral("interpolation"), 0);
        check(rot.execute(), QStringLiteral("图像旋转(OpenCV)：180° 最近邻应成功，原因=%1")
                                 .arg(rot.getParam(QStringLiteral("lastError")).toString()));
        out = imageOf(rot);
        cv::Point nonZeroPt(-1, -1);
        if (!out.empty()) {
            std::vector<cv::Point> pts;
            cv::findNonZero(out, pts);
            if (pts.size() == 1)
                nonZeroPt = pts.front();
        }
        check(out.size() == src.size() && cv::countNonZero(out) == 1
                  && nonZeroPt == cv::Point(2, 3),
              QStringLiteral("图像旋转(OpenCV)：180° 最近邻应把 (1,2) 映到 (3,2)，尺寸=%1x%2 非零=%3 位置=(%4,%5)")
                  .arg(out.cols).arg(out.rows).arg(cv::countNonZero(out))
                  .arg(nonZeroPt.y).arg(nonZeroPt.x));
        rot.setInputData(0, makeFourChannel(5, 5));
        check(!rot.execute(), QStringLiteral("图像旋转(OpenCV)：4 通道必须失败"));
        check(rot.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("通道"))
                  && !rot.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !rot.getOutputData(0) && !rot.getOutputData(1),
              QStringLiteral("图像旋转(OpenCV)：4 通道必须写原因且不残留输出"));
        RawParamAccessNode<OpencvRotateNode> raw;
        raw.init();
        raw.setRawInputImage(makeImage(src));
        raw.setRawParam(QStringLiteral("rotateAngle"), nan);
        raw.run(false);
        check(raw.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("有限数"))
                  && !raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && raw.getOutputData(0).isNull()
                  && raw.getOutputData(1).isNull(),
              QStringLiteral("图像旋转(OpenCV)：非有限角度必须写原因且不残留输出"));
    }

    // 8) 组合链：OpenCV 硬阈值输出二值图 → OpenCV 灰度统计，检查均值/最值真值
    {
        cv::Mat src(8, 8, CV_8UC1, cv::Scalar(50));
        src.colRange(4, 8).setTo(cv::Scalar(120));   // 32 个区间内像素 → 255
        OpencvThresholdNode threshold;
        threshold.init();
        threshold.setParam(QStringLiteral("binaryType"), 0);
        threshold.setParam(QStringLiteral("lowThreshold"), 100);
        threshold.setParam(QStringLiteral("highThreshold"), 150);
        threshold.setInputData(0, makeImage(src));
        check(threshold.execute(), QStringLiteral("组合链：OpenCV 阈值应成功"));
        const bool thValid = threshold.getOutputData(0)
            && threshold.getOutputData(0)->getHImage().IsInitialized();
        auto binaryObject = QSharedPointer<DataObject>::create();
        if (thValid)
            binaryObject->setHImage(threshold.getOutputData(0)->getHImage());
        OpencvPixelStatsNode stats;
        stats.init();
        stats.setInputData(0, binaryObject);
        const bool statsOk = stats.execute();
        check(thValid && statsOk
                  && qAbs(numberAt(stats, 1) - 0.0) < 1e-9
                  && qAbs(numberAt(stats, 2) - 255.0) < 1e-9
                  && qAbs(numberAt(stats, 3) - 127.5) < 1e-9,
              QStringLiteral("组合链：二值图统计 min/max/mean 应为 (0,255,127.5)，实际=(%1,%2,%3) thValid=%4 exec=%5 原因=%6")
                  .arg(numberAt(stats, 1)).arg(numberAt(stats, 2)).arg(numberAt(stats, 3))
                  .arg(thValid).arg(statsOk)
                  .arg(stats.getParam(QStringLiteral("lastError")).toString()));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-054 识别/分类/跟踪族纵切：QR/ZXing 编解码真值与失败清场、Tesseract 失败与资源恢复、
// 分类训练→推理闭环、跟踪中心真值与非法输入清场、DeepOCR 缺输入守卫。
void NodeExecuteSmokeTest::recognitionAndTrackingFamilyFailuresAndChain()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    auto makeFourChannel = [&makeImage](int w, int h) {
        ChannelMergeNode merge;
        merge.init();
        for (int i = 0; i < 4; ++i)
            merge.setInputData(i, makeImage(cv::Mat(h, w, CV_8UC1, cv::Scalar(30 + i * 20))));
        return merge.execute() ? merge.getOutputData(0) : QSharedPointer<DataObject>();
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    cv::Ptr<cv::QRCodeEncoder> encoder = cv::QRCodeEncoder::create();
    cv::Mat qrBase;
    if (encoder)
        encoder->encode("VFP-QR-2026", qrBase);
    cv::Mat qrImage;
    if (!qrBase.empty())
        cv::resize(qrBase, qrImage, cv::Size(), 4.0, 4.0, cv::INTER_NEAREST);
    check(!qrImage.empty(), QStringLiteral("识别族：QR 测试图生成失败"));

    // 1) OpencvQrNode：编码→解码真值、无码/4 通道/16 位失败原因与参数/输出清场
    if (!qrImage.empty()) {
        OpencvQrNode qr;
        qr.init();
        qr.setInputData(0, makeImage(qrImage));
        check(qr.execute(), QStringLiteral("二维码解码：真实二维码应成功"));
        check(qr.getParam(QStringLiteral("qrText")).toString() == QStringLiteral("VFP-QR-2026")
                  && qr.getParam(QStringLiteral("decodeCount")).toInt() == 1
                  && qr.getParam(QStringLiteral("moduleStatus")).toBool()
                  && qr.getOutputData(1)
                  && qr.getOutputData(1)->getData().toString() == QStringLiteral("VFP-QR-2026"),
              QStringLiteral("二维码解码：内容/计数/字符串输出真值不符，实际=%1")
                  .arg(qr.getParam(QStringLiteral("qrText")).toString()));
        qr.setInputData(0, makeImage(cv::Mat(120, 120, CV_8UC1, cv::Scalar(255))));
        check(!qr.execute(), QStringLiteral("二维码解码：空白图必须失败"));
        check(qr.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("未识别到二维码"))
                  && qr.getParam(QStringLiteral("qrText")).toString().isEmpty()
                  && qr.getParam(QStringLiteral("decodeCount")).toInt() == 0
                  && !qr.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !qr.getOutputData(0) && !qr.getOutputData(1),
              QStringLiteral("二维码解码：无结果轮不得残留上一轮文本/计数/输出，原因=%1")
                  .arg(qr.getParam(QStringLiteral("lastError")).toString()));
        qr.setInputData(0, makeFourChannel(16, 16));
        check(!qr.execute()
                  && qr.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("通道"))
                  && qr.getParam(QStringLiteral("decodeCount")).toInt() == 0
                  && qr.getParam(QStringLiteral("qrText")).toString().isEmpty(),
              QStringLiteral("二维码解码：4 通道必须失败并说明通道限制，原因=%1")
                  .arg(qr.getParam(QStringLiteral("lastError")).toString()));
        qr.setInputData(0, makeImage(cv::Mat(16, 16, CV_16UC1, cv::Scalar(1000))));
        check(!qr.execute()
                  && qr.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("8 位")),
              QStringLiteral("二维码解码：16 位必须失败并说明位深限制，原因=%1")
                  .arg(qr.getParam(QStringLiteral("lastError")).toString()));
    }

    // 2) ZxingBarcodeNode：同一二维码解码真值、无码/4 通道/16 位失败清场
    if (!qrImage.empty()) {
        ZxingBarcodeNode zx;
        zx.init();
        zx.setInputData(0, makeImage(qrImage));
        check(zx.execute(), QStringLiteral("ZXing条码解码：真实二维码应成功"));
        check(zx.getParam(QStringLiteral("barcodeText")).toString() == QStringLiteral("VFP-QR-2026")
                  && zx.getParam(QStringLiteral("barcodeFormat")).toString().contains(
                      QStringLiteral("QR"))
                  && zx.getOutputData(1)
                  && zx.getOutputData(1)->getData().toString() == QStringLiteral("VFP-QR-2026"),
              QStringLiteral("ZXing条码解码：内容/格式/字符串输出真值不符，实际=%1|%2")
                  .arg(zx.getParam(QStringLiteral("barcodeText")).toString(),
                       zx.getParam(QStringLiteral("barcodeFormat")).toString()));
        zx.setInputData(0, makeImage(cv::Mat(120, 120, CV_8UC1, cv::Scalar(255))));
        check(!zx.execute()
                  && zx.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("未识别到条码"))
                  && zx.getParam(QStringLiteral("barcodeText")).toString().isEmpty()
                  && zx.getParam(QStringLiteral("barcodeFormat")).toString().isEmpty()
                  && !zx.getOutputData(0) && !zx.getOutputData(1),
              QStringLiteral("ZXing条码解码：无结果轮不得残留上一轮内容/格式/输出，原因=%1")
                  .arg(zx.getParam(QStringLiteral("lastError")).toString()));
        zx.setInputData(0, makeFourChannel(16, 16));
        check(!zx.execute()
                  && zx.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("通道"))
                  && zx.getParam(QStringLiteral("barcodeText")).toString().isEmpty(),
              QStringLiteral("ZXing条码解码：4 通道必须失败并说明通道限制，原因=%1")
                  .arg(zx.getParam(QStringLiteral("lastError")).toString()));
        zx.setInputData(0, makeImage(cv::Mat(16, 16, CV_16UC1, cv::Scalar(1000))));
        check(!zx.execute()
                  && zx.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("8 位")),
              QStringLiteral("ZXing条码解码：16 位必须失败并说明位深限制，原因=%1")
                  .arg(zx.getParam(QStringLiteral("lastError")).toString()));
    }

    // 3) TesseractOcrNode：缺资源初始化失败写原因且不污染文本；16 位/4 通道显式拒绝；
    //    资源可用时验证真实识别与成功→失败清场（不可用时不把缺资源伪装成通过）
    {
        TesseractOcrNode tess;
        tess.init();
        tess.setParam(QStringLiteral("tessdataPath"),
                      QStringLiteral("__vfp_missing_tessdata__"));
        tess.setInputData(0, makeImage(cv::Mat(64, 160, CV_8UC1, cv::Scalar(255))));
        check(!tess.execute()
                  && tess.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("初始化失败"))
                  && tess.getParam(QStringLiteral("ocrText")).toString().isEmpty()
                  && !tess.getOutputData(0) && !tess.getOutputData(1),
              QStringLiteral("TesseractOCR：缺语言数据应失败并写初始化原因，原因=%1")
                  .arg(tess.getParam(QStringLiteral("lastError")).toString()));
        tess.setInputData(0, makeImage(cv::Mat(16, 16, CV_16UC1, cv::Scalar(1000))));
        check(!tess.execute()
                  && tess.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("8 位")),
              QStringLiteral("TesseractOCR：16 位必须失败并说明位深限制"));
        tess.setInputData(0, makeFourChannel(16, 16));
        check(!tess.execute()
                  && tess.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("通道")),
              QStringLiteral("TesseractOCR：4 通道必须失败并说明通道限制"));

        QString tessdata;
        for (const QString &candidate : {QStringLiteral("../thirdparty/tesseract/tessdata"),
                                         QStringLiteral("thirdparty/tesseract/tessdata"),
                                         QStringLiteral("tessdata")}) {
            if (QFileInfo::exists(candidate + QStringLiteral("/eng.traineddata"))) {
                tessdata = candidate;
                break;
            }
        }
        if (!tessdata.isEmpty()) {
            tess.setParam(QStringLiteral("tessdataPath"), tessdata);
            cv::Mat textImg(120, 480, CV_8UC1, cv::Scalar(255));
            cv::putText(textImg, "VFP OCR 2026", cv::Point(20, 75),
                        cv::FONT_HERSHEY_SIMPLEX, 1.6, cv::Scalar(0), 3);
            tess.setInputData(0, makeImage(textImg));
            const bool ok = tess.execute();
            const QString recognized = tess.getParam(QStringLiteral("ocrText")).toString();
            check(ok && recognized.contains(QStringLiteral("VFP"))
                      && tess.getParam(QStringLiteral("ocrTextLength")).toInt() > 0
                      && tess.getParam(QStringLiteral("confidence")).toDouble() > 0.0
                      && tess.getOutputData(1),
                  QStringLiteral("TesseractOCR：真实文字图应识别含 VFP，实际=%1 原因=%2")
                      .arg(recognized, tess.getParam(QStringLiteral("lastError")).toString()));
            tess.setParam(QStringLiteral("tessdataPath"),
                          QStringLiteral("__vfp_missing_tessdata__"));
            check(!tess.execute()
                      && tess.getParam(QStringLiteral("ocrText")).toString().isEmpty()
                      && qAbs(tess.getParam(QStringLiteral("confidence")).toDouble()) < 1e-9
                      && tess.getParam(QStringLiteral("ocrTextLength")).toInt() == 0
                      && tess.getParam(QStringLiteral("ocrLineCount")).toInt() == 0
                      && tess.getParam(QStringLiteral("ocrWordCount")).toInt() == 0
                      && !tess.getOutputData(0) && !tess.getOutputData(1),
                  QStringLiteral("TesseractOCR：成功后失败不得残留文本/置信度/计数/输出，原因=%1")
                      .arg(tess.getParam(QStringLiteral("lastError")).toString()));
        }
    }

    // 4) OpencvClassifyNode：训练小模型→成功推理；无模型/坏模型/4 通道/16 位失败清场
    {
        QTemporaryDir dir;
        check(dir.isValid(), QStringLiteral("分类推理：临时目录不可用"));
        const QString modelPath = dir.filePath(QStringLiteral("model.yaml"));
        OpencvClassifyNode cls;
        cls.init();
        cls.setInputData(0, makeImage(cv::Mat(64, 64, CV_8UC1, cv::Scalar(128))));
        check(!cls.execute()
                  && !cls.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && cls.getParam(QStringLiteral("classId")).toInt() == -1,
              QStringLiteral("分类推理：无模型必须失败并写原因"));

        bool trained = false;
        if (dir.isValid()) {
            QDir root(dir.path());
            root.mkpath(QStringLiteral("train/bright"));
            root.mkpath(QStringLiteral("train/dark"));
            for (int i = 0; i < 3; ++i) {
                cv::Mat bright(64, 64, CV_8UC1, cv::Scalar(220));
                cv::Mat dark(64, 64, CV_8UC1, cv::Scalar(25));
                bright(cv::Rect(8 + i * 4, 10, 18, 22)).setTo(cv::Scalar(120));
                dark(cv::Rect(8 + i * 4, 10, 18, 22)).setTo(cv::Scalar(25));
                cv::imwrite(root.filePath(QStringLiteral("train/bright/%1.png").arg(i)).toLocal8Bit().toStdString(), bright);
                cv::imwrite(root.filePath(QStringLiteral("train/dark/%1.png").arg(i)).toLocal8Bit().toStdString(), dark);
            }
            const ClsTrainer::TrainStats stats = ClsTrainer::trainFromDir(
                root.filePath(QStringLiteral("train")).toLocal8Bit().toStdString(),
                modelPath.toLocal8Bit().toStdString(), 1, 4, 60);
            trained = stats.ok;
            check(trained, QStringLiteral("分类推理：测试模型训练失败：%1")
                               .arg(QString::fromStdString(stats.error)));
        }
        if (trained) {
            cls.setParam(QStringLiteral("modelPath"), modelPath);
            cv::Mat dark(64, 64, CV_8UC1, cv::Scalar(25));
            dark(cv::Rect(8, 10, 18, 22)).setTo(cv::Scalar(25));
            cls.setInputData(0, makeImage(dark));
            const bool ok = cls.execute();
            check(ok && cls.getParam(QStringLiteral("className")).toString() == QStringLiteral("dark")
                      && cls.getParam(QStringLiteral("classId")).toInt() >= 0
                      && cls.getParam(QStringLiteral("confidence")).toDouble() > 0.0
                      && cls.getOutputData(1),
                  QStringLiteral("分类推理：暗图应归为 dark，实际=%1 id=%2 conf=%3 原因=%4")
                      .arg(cls.getParam(QStringLiteral("className")).toString())
                      .arg(cls.getParam(QStringLiteral("classId")).toInt())
                      .arg(cls.getParam(QStringLiteral("confidence")).toDouble())
                      .arg(cls.getParam(QStringLiteral("lastError")).toString()));
            cls.setInputData(0, makeFourChannel(64, 64));
            check(!cls.execute()
                      && cls.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("通道"))
                      && cls.getParam(QStringLiteral("classId")).toInt() == -1
                      && cls.getParam(QStringLiteral("className")).toString().isEmpty()
                      && !cls.getOutputData(0) && !cls.getOutputData(1),
                  QStringLiteral("分类推理：4 通道必须失败清读数与输出，原因=%1")
                      .arg(cls.getParam(QStringLiteral("lastError")).toString()));
            cls.setInputData(0, makeImage(cv::Mat(64, 64, CV_16UC1, cv::Scalar(1000))));
            check(!cls.execute()
                      && cls.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("8 位"))
                      && cls.getParam(QStringLiteral("classId")).toInt() == -1
                      && !cls.getOutputData(1),
                  QStringLiteral("分类推理：16 位必须失败清读数与输出，原因=%1")
                      .arg(cls.getParam(QStringLiteral("lastError")).toString()));

            // OP-072 边界：同路径覆盖模型但保留原 mtime，缓存键必须含文件大小才能重载换型。
            const QFileInfo modelInfoA(modelPath);
            const QDateTime mtimeA = modelInfoA.lastModified();
            const qint64 sizeA = modelInfoA.size();
            QDir root2(dir.path());
            for (const QString &clsName : {QStringLiteral("bright"), QStringLiteral("dark"),
                                          QStringLiteral("gray")}) {
                root2.mkpath(QStringLiteral("train2/") + clsName);
            }
            for (int i = 0; i < 3; ++i) {
                cv::Mat b(64, 64, CV_8UC1, cv::Scalar(230));
                b(cv::Rect(8 + i * 4, 10, 18, 22)).setTo(cv::Scalar(100));
                cv::Mat d(64, 64, CV_8UC1, cv::Scalar(20));
                d(cv::Rect(8 + i * 4, 10, 18, 22)).setTo(cv::Scalar(60));
                cv::Mat g(64, 64, CV_8UC1, cv::Scalar(128));
                cv::rectangle(g, cv::Rect(5, 5 + i * 3, 50, 12), cv::Scalar(200), cv::FILLED);
                cv::imwrite(root2.filePath(QStringLiteral("train2/bright/%1.png").arg(i)).toLocal8Bit().toStdString(), b);
                cv::imwrite(root2.filePath(QStringLiteral("train2/dark/%1.png").arg(i)).toLocal8Bit().toStdString(), d);
                cv::imwrite(root2.filePath(QStringLiteral("train2/gray/%1.png").arg(i)).toLocal8Bit().toStdString(), g);
            }
            const ClsTrainer::TrainStats stats2 = ClsTrainer::trainFromDir(
                root2.filePath(QStringLiteral("train2")).toLocal8Bit().toStdString(),
                modelPath.toLocal8Bit().toStdString(), 1, 4, 120);
            bool replacedSameMtime = stats2.ok && stats2.classes == 3;
            if (replacedSameMtime) {
                QFile modelFile(modelPath);
                replacedSameMtime = modelFile.open(QIODevice::ReadWrite)
                    && modelFile.setFileTime(mtimeA, QFileDevice::FileModificationTime);
                modelFile.close();
            }
            check(replacedSameMtime && QFileInfo(modelPath).size() != sizeA,
                  QStringLiteral("分类推理：三分类替换模型准备失败 ok=%1 classes=%2 sizeA=%3 sizeB=%4")
                      .arg(stats2.ok).arg(stats2.classes).arg(sizeA).arg(QFileInfo(modelPath).size()));
            if (replacedSameMtime) {
                cv::Mat gray(64, 64, CV_8UC1, cv::Scalar(128));
                cv::rectangle(gray, cv::Rect(5, 8, 50, 12), cv::Scalar(200), cv::FILLED);
                cls.setInputData(0, makeImage(gray));
                const bool ok2 = cls.execute();
                check(ok2 && cls.getParam(QStringLiteral("className")).toString() == QStringLiteral("gray")
                          && cls.getParam(QStringLiteral("classId")).toInt() >= 0,
                      QStringLiteral("分类推理：同 mtime 换模型后仍命中旧缓存，实际类=%1 原因=%2")
                          .arg(cls.getParam(QStringLiteral("className")).toString())
                          .arg(cls.getParam(QStringLiteral("lastError")).toString()));
            }
        }
        const QString badModel = dir.filePath(QStringLiteral("bad.yaml"));
        QFile badFile(badModel);
        if (badFile.open(QIODevice::WriteOnly)) {
            badFile.write("not a valid classifier model");
            badFile.close();
        }
        cls.setParam(QStringLiteral("modelPath"), badModel);
        cls.setInputData(0, makeImage(cv::Mat(64, 64, CV_8UC1, cv::Scalar(128))));
        check(!cls.execute()
                  && !cls.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && cls.getParam(QStringLiteral("classId")).toInt() == -1
                  && cls.getParam(QStringLiteral("className")).toString().isEmpty(),
              QStringLiteral("分类推理：坏模型必须失败并写原因"));
    }

    // 5) OpencvTrackNode：同图/平移图跟踪中心真值；非法区域/4 通道/16 位失败清场
    {
        auto makeTrackScene = [](int rectX, int rectY) {
            cv::Mat img(100, 100, CV_8UC1, cv::Scalar(30));
            cv::rectangle(img, cv::Rect(rectX, rectY, 20, 20), cv::Scalar(220), cv::FILLED);
            cv::rectangle(img, cv::Rect(rectX + 4, rectY + 4, 8, 8), cv::Scalar(80), cv::FILLED);
            return img;
        };
        OpencvTrackNode track;
        track.init();
        track.setParam(QStringLiteral("initX"), 30.0);
        track.setParam(QStringLiteral("initY"), 30.0);
        track.setParam(QStringLiteral("initW"), 20.0);
        track.setParam(QStringLiteral("initH"), 20.0);
        track.setParam(QStringLiteral("searchMargin"), 20);
        track.setParam(QStringLiteral("minScore"), 0.5);
        track.setParam(QStringLiteral("drawBox"), false);
        track.setInputData(0, makeImage(makeTrackScene(30, 30)));
        check(track.execute(), QStringLiteral("目标跟踪：初始帧应成功"));
        check(qAbs(track.getParam(QStringLiteral("trackCol")).toDouble() - 40.0) < 0.51
                  && qAbs(track.getParam(QStringLiteral("trackRow")).toDouble() - 40.0) < 0.51
                  && track.getParam(QStringLiteral("trackScore")).toDouble() > 0.8
                  && track.getOutputData(1),
              QStringLiteral("目标跟踪：初始中心应≈(40,40)，实际=(%1,%2) score=%3")
                  .arg(track.getParam(QStringLiteral("trackCol")).toDouble())
                  .arg(track.getParam(QStringLiteral("trackRow")).toDouble())
                  .arg(track.getParam(QStringLiteral("trackScore")).toDouble()));
        track.setInputData(0, makeImage(makeTrackScene(35, 32)));
        check(track.execute(), QStringLiteral("目标跟踪：平移帧应成功"));
        check(qAbs(track.getParam(QStringLiteral("trackCol")).toDouble() - 45.0) < 0.51
                  && qAbs(track.getParam(QStringLiteral("trackRow")).toDouble() - 42.0) < 0.51
                  && track.getParam(QStringLiteral("trackScore")).toDouble() > 0.8,
              QStringLiteral("目标跟踪：平移后中心应≈(45,42)，实际=(%1,%2)")
                  .arg(track.getParam(QStringLiteral("trackCol")).toDouble())
                  .arg(track.getParam(QStringLiteral("trackRow")).toDouble()));

        track.setParam(QStringLiteral("initX"), 500.0);
        track.setInputData(0, makeImage(makeTrackScene(30, 30)));
        check(!track.execute()
                  && track.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("跟踪区域无效"))
                  && qAbs(track.getParam(QStringLiteral("trackCol")).toDouble()) < 1e-9
                  && qAbs(track.getParam(QStringLiteral("trackRow")).toDouble()) < 1e-9
                  && qAbs(track.getParam(QStringLiteral("trackScore")).toDouble()) < 1e-9
                  && !track.getOutputData(0) && !track.getOutputData(1),
              QStringLiteral("目标跟踪：非法区域必须失败清读数与输出，原因=%1")
                  .arg(track.getParam(QStringLiteral("lastError")).toString()));
        track.setParam(QStringLiteral("initX"), 30.0);
        track.setInputData(0, makeFourChannel(100, 100));
        check(!track.execute()
                  && track.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("通道"))
                  && qAbs(track.getParam(QStringLiteral("trackScore")).toDouble()) < 1e-9
                  && !track.getOutputData(1),
              QStringLiteral("目标跟踪：4 通道必须失败清读数与输出，原因=%1")
                  .arg(track.getParam(QStringLiteral("lastError")).toString()));
        track.setInputData(0, makeImage(cv::Mat(100, 100, CV_16UC1, cv::Scalar(1000))));
        check(!track.execute()
                  && track.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("8 位"))
                  && qAbs(track.getParam(QStringLiteral("trackScore")).toDouble()) < 1e-9,
              QStringLiteral("目标跟踪：16 位必须失败清读数，原因=%1")
                  .arg(track.getParam(QStringLiteral("lastError")).toString()));
    }

    // 6) DeepOcrNode（项目唯一获批的 HALCON 算法）：缺输入直接执行必须写原因且不残留输出
    {
        DeepOcrNode ocr;
        ocr.init();
        ocr.run(false);
        check(ocr.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("缺少输入图像"))
                  && !ocr.getParam(QStringLiteral("moduleStatus")).toBool()
                  && ocr.getParam(QStringLiteral("ocrText")).toString().isEmpty()
                  && ocr.getParam(QStringLiteral("ocrCount")).toInt() == 0
                  && !ocr.getOutputData(0) && !ocr.getOutputData(1) && !ocr.getOutputData(2),
              QStringLiteral("HALCON DeepOCR：缺输入必须写原因并清输出，原因=%1")
                  .arg(ocr.getParam(QStringLiteral("lastError")).toString()));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-054 裁剪/图像算术/分类训练/特征检索纵切：真值、边界钳制、失败清读数与输出、
// 训练落盘→推理输入可用、特征检索异常守卫与旧结果清场。
void NodeExecuteSmokeTest::cropArithTrainingAndFeatureSearchFamilyFailuresAndChain()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    auto makeFourChannel = [&makeImage](int w, int h) {
        ChannelMergeNode merge;
        merge.init();
        for (int i = 0; i < 4; ++i)
            merge.setInputData(i, makeImage(cv::Mat(h, w, CV_8UC1, cv::Scalar(30 + i * 20))));
        return merge.execute() ? merge.getOutputData(0) : QSharedPointer<DataObject>();
    };
    auto imageOf = [](HalconNode &node, int port) {
        auto obj = node.getOutputData(port);
        if (!obj)
            return cv::Mat();
        const HalconCpp::HImage img = obj->getHImage();
        return img.IsInitialized() ? OpencvUtil::himageToMat(img) : cv::Mat();
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    // 1) OpencvCropNode：ROI 真值、越界钳制回显同口径、4 通道失败清有效 ROI 与输出
    {
        cv::Mat src(20, 30, CV_8UC1);
        for (int r = 0; r < src.rows; ++r)
            for (int c = 0; c < src.cols; ++c)
                src.at<uchar>(r, c) = static_cast<uchar>((r * 7 + c * 3) % 251);
        OpencvCropNode crop;
        crop.init();
        crop.setParam(QStringLiteral("row"), 5);
        crop.setParam(QStringLiteral("column"), 7);
        crop.setParam(QStringLiteral("height"), 6);
        crop.setParam(QStringLiteral("width"), 4);
        crop.setInputData(0, makeImage(src));
        check(crop.execute(), QStringLiteral("ROI裁剪：合法 ROI 应成功"));
        cv::Mat out = imageOf(crop, 1);
        bool pixelsMatch = (out.rows == 6 && out.cols == 4);
        if (pixelsMatch) {
            for (int r = 0; r < out.rows && pixelsMatch; ++r)
                for (int c = 0; c < out.cols; ++c)
                    if (out.at<uchar>(r, c) != src.at<uchar>(r + 5, c + 7)) {
                        pixelsMatch = false;
                        break;
                    }
        }
        check(pixelsMatch
                  && crop.getParam(QStringLiteral("roiEffectiveCol")).toInt() == 7
                  && crop.getParam(QStringLiteral("roiEffectiveRow")).toInt() == 5
                  && crop.getParam(QStringLiteral("roiEffectiveWidth")).toInt() == 4
                  && crop.getParam(QStringLiteral("roiEffectiveHeight")).toInt() == 6,
              QStringLiteral("ROI裁剪：内容/有效区域真值不符，尺寸=%1x%2")
                  .arg(out.cols).arg(out.rows));
        crop.setParam(QStringLiteral("row"), 19);
        crop.setParam(QStringLiteral("column"), 29);
        crop.setParam(QStringLiteral("height"), 100);
        crop.setParam(QStringLiteral("width"), 100);
        check(crop.execute(), QStringLiteral("ROI裁剪：越界 ROI 应按边界钳制成功"));
        out = imageOf(crop, 1);
        check(out.rows == 1 && out.cols == 1
                  && out.at<uchar>(0, 0) == src.at<uchar>(19, 29)
                  && crop.getParam(QStringLiteral("roiEffectiveCol")).toInt() == 29
                  && crop.getParam(QStringLiteral("roiEffectiveRow")).toInt() == 19
                  && crop.getParam(QStringLiteral("roiEffectiveWidth")).toInt() == 1
                  && crop.getParam(QStringLiteral("roiEffectiveHeight")).toInt() == 1,
              QStringLiteral("ROI裁剪：越界钳制回显应与实际输出同口径"));
        crop.setInputData(0, makeFourChannel(20, 30));
        check(!crop.execute()
                  && crop.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("通道"))
                  && !crop.hasParam(QStringLiteral("roiEffectiveCol"))
                  && !crop.hasParam(QStringLiteral("roiEffectiveRow"))
                  && !crop.hasParam(QStringLiteral("roiEffectiveWidth"))
                  && !crop.hasParam(QStringLiteral("roiEffectiveHeight"))
                  && !crop.getOutputData(0) && !crop.getOutputData(1),
              QStringLiteral("ROI裁剪：4 通道必须失败并清有效 ROI/输出，原因=%1")
                  .arg(crop.getParam(QStringLiteral("lastError")).toString()));
    }

    // 2) OpencvImageArithNode：四则运算真值、图像操作数、尺寸不一致/除零/4 通道/NaN 常数失败清场
    {
        OpencvImageArithNode arith;
        arith.init();
        arith.setInputData(0, makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(100))));
        arith.setParam(QStringLiteral("operandType"), 0);
        arith.setParam(QStringLiteral("constant"), 50.0);
        arith.setParam(QStringLiteral("op"), 0);
        check(arith.execute() && imageOf(arith, 1).at<uchar>(0, 0) == 150,
              QStringLiteral("图像运算：100+50 应为 150"));
        arith.setParam(QStringLiteral("op"), 1);
        check(arith.execute() && imageOf(arith, 1).at<uchar>(0, 0) == 50,
              QStringLiteral("图像运算：100-50 应为 50"));
        arith.setParam(QStringLiteral("op"), 2);
        arith.setParam(QStringLiteral("constant"), 2.0);
        check(arith.execute() && imageOf(arith, 1).at<uchar>(0, 0) == 200,
              QStringLiteral("图像运算：100*2 应为 200"));
        arith.setParam(QStringLiteral("op"), 3);
        check(arith.execute() && imageOf(arith, 1).at<uchar>(0, 0) == 50,
              QStringLiteral("图像运算：100/2 应为 50"));
        arith.setParam(QStringLiteral("operandType"), 1);
        arith.setParam(QStringLiteral("op"), 0);
        arith.setInputData(1, makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(20))));
        check(arith.execute() && imageOf(arith, 1).at<uchar>(0, 0) == 120,
              QStringLiteral("图像运算：100+20 应为 120"));
        arith.setInputData(1, makeImage(cv::Mat(4, 4, CV_8UC1, cv::Scalar(20))));
        check(!arith.execute()
                  && arith.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("尺寸"))
                  && !arith.getOutputData(0) && !arith.getOutputData(1),
              QStringLiteral("图像运算：尺寸不一致必须失败并清输出，原因=%1")
                  .arg(arith.getParam(QStringLiteral("lastError")).toString()));
        arith.setParam(QStringLiteral("operandType"), 0);
        arith.setParam(QStringLiteral("op"), 3);
        arith.setParam(QStringLiteral("constant"), 0.0);
        check(!arith.execute()
                  && arith.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("除数"))
                  && !arith.getOutputData(1),
              QStringLiteral("图像运算：除数常数为 0 必须失败并清输出"));
        arith.setParam(QStringLiteral("op"), 0);
        arith.setInputData(0, makeFourChannel(8, 8));
        check(!arith.execute()
                  && arith.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("通道"))
                  && !arith.getOutputData(0) && !arith.getOutputData(1),
              QStringLiteral("图像运算：4 通道必须失败并清输出，原因=%1")
                  .arg(arith.getParam(QStringLiteral("lastError")).toString()));
        RawParamAccessNode<OpencvImageArithNode> raw;
        raw.init();
        raw.setRawInputImage(makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(100))));
        raw.setRawParam(QStringLiteral("constant"), std::numeric_limits<double>::quiet_NaN());
        raw.run(false);
        check(raw.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("有限数"))
                  && !raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && raw.getOutputData(0).isNull() && raw.getOutputData(1).isNull(),
              QStringLiteral("图像运算：非有限常数必须失败并清输出，原因=%1")
                  .arg(raw.getParam(QStringLiteral("lastError")).toString()));
    }

    // 3) OpencvTrainClassifierNode：训练成功落盘与读数真值；成功后失败清训练状态/读数/输出
    {
        QTemporaryDir dir;
        check(dir.isValid(), QStringLiteral("分类器训练：临时目录不可用"));
        OpencvTrainClassifierNode trainer;
        trainer.init();
        trainer.setInputData(0, makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(128))));
        check(!trainer.execute()
                  && !trainer.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && trainer.getParam(QStringLiteral("sampleCount")).toInt() == 0
                  && !trainer.getOutputData(0) && !trainer.getOutputData(1),
              QStringLiteral("分类器训练：缺少目录/保存路径必须失败清读数与输出"));
        bool trained = false;
        if (dir.isValid()) {
            QDir root(dir.path());
            root.mkpath(QStringLiteral("train/bright"));
            root.mkpath(QStringLiteral("train/dark"));
            for (int i = 0; i < 3; ++i) {
                cv::Mat bright(64, 64, CV_8UC1, cv::Scalar(220));
                cv::Mat dark(64, 64, CV_8UC1, cv::Scalar(25));
                bright(cv::Rect(8 + i * 4, 10, 18, 22)).setTo(cv::Scalar(120));
                cv::imwrite(root.filePath(QStringLiteral("train/bright/%1.png").arg(i)).toLocal8Bit().toStdString(), bright);
                cv::imwrite(root.filePath(QStringLiteral("train/dark/%1.png").arg(i)).toLocal8Bit().toStdString(), dark);
            }
            const QString modelPath = dir.filePath(QStringLiteral("trained.yaml"));
            trainer.setParam(QStringLiteral("trainDir"), root.filePath(QStringLiteral("train")));
            trainer.setParam(QStringLiteral("saveModelPath"), modelPath);
            trainer.setParam(QStringLiteral("featureMode"), 1);
            trainer.setParam(QStringLiteral("hiddenNeurons"), 4);
            trainer.setParam(QStringLiteral("maxIterations"), 60);
            trained = trainer.execute();
            check(trained
                      && trainer.getParam(QStringLiteral("sampleCount")).toInt() == 6
                      && trainer.getParam(QStringLiteral("classCount")).toInt() == 2
                      && trainer.getParam(QStringLiteral("featDim")).toInt() == 1024
                      && !trainer.getParam(QStringLiteral("trainStatus")).toString().isEmpty()
                      && QFileInfo::exists(modelPath)
                      && trainer.getOutputData(1),
                  QStringLiteral("分类器训练：应训练 6 样本/2 类/1024 维并落盘，原因=%1")
                      .arg(trainer.getParam(QStringLiteral("lastError")).toString()));
            trainer.setParam(QStringLiteral("trainDir"), dir.filePath(QStringLiteral("missing_dir")));
            check(!trainer.execute()
                      && !trainer.getParam(QStringLiteral("lastError")).toString().isEmpty()
                      && trainer.getParam(QStringLiteral("trainStatus")).toString().isEmpty()
                      && trainer.getParam(QStringLiteral("sampleCount")).toInt() == 0
                      && trainer.getParam(QStringLiteral("classCount")).toInt() == 0
                      && trainer.getParam(QStringLiteral("featDim")).toInt() == 0
                      && !trainer.getOutputData(0) && !trainer.getOutputData(1),
                  QStringLiteral("分类器训练：成功后失败不得残留训练状态/读数/输出，原因=%1")
                      .arg(trainer.getParam(QStringLiteral("lastError")).toString()));
        }
    }

    // 4) FeatureSearchNode：4 通道失败清旧命中明细/输出，原因明确
    {
        RawParamAccessNode<FeatureSearchNode> raw;
        raw.init();
        raw.setRawParam(QStringLiteral("hitCount"), 7);
        raw.setRawParam(QStringLiteral("topName"), QStringLiteral("stale"));
        raw.setRawParam(QStringLiteral("topScore"), 0.9);
        raw.setRawParam(QStringLiteral("topMatches"), 11);
        raw.setRawParam(QStringLiteral("topInliers"), 5);
        raw.setRawInputImage(makeFourChannel(64, 64));
        raw.run(false);
        check(raw.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("通道"))
                  && !raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && raw.getParam(QStringLiteral("hitCount")).toInt() == 0
                  && raw.getParam(QStringLiteral("topName")).toString().isEmpty()
                  && qAbs(raw.getParam(QStringLiteral("topScore")).toDouble()) < 1e-9
                  && raw.getParam(QStringLiteral("topMatches")).toInt() == 0
                  && raw.getParam(QStringLiteral("topInliers")).toInt() == 0
                  && raw.getOutputData(0).isNull()
                  && raw.getOutputData(1).isNull()
                  && raw.getOutputData(2).isNull(),
              QStringLiteral("特征检索：4 通道必须失败并清命中明细/输出，原因=%1")
                  .arg(raw.getParam(QStringLiteral("lastError")).toString()));
        // 有图但无命中：lastError 必须与 searchNote 同步（写代理赋值曾静默 no-op）
        raw.setRawInputImage(makeImage(cv::Mat(64, 64, CV_8UC1, cv::Scalar(128))));
        raw.run(false);
        const QString searchNote = raw.getParam(QStringLiteral("searchNote")).toString();
        check(!raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && searchNote.startsWith(QStringLiteral("未命中"))
                  && raw.getParam(QStringLiteral("lastError")).toString() == searchNote,
              QStringLiteral("特征检索：无命中时 lastError 必须与 searchNote 同步，note=%1 err=%2")
                  .arg(searchNote, raw.getParam(QStringLiteral("lastError")).toString()));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-054 缺陷/异常检测族失败清理：每轮清读数/对齐回显/输出，缺图/4 通道/缺黄金图/坏基线写原因。
void NodeExecuteSmokeTest::defectAndAnomalyFamilyFailureCleanup()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    auto makeFourChannel = [&makeImage](int w, int h) {
        ChannelMergeNode merge;
        merge.init();
        for (int i = 0; i < 4; ++i)
            merge.setInputData(i, makeImage(cv::Mat(h, w, CV_8UC1, cv::Scalar(30 + i * 20))));
        return merge.execute() ? merge.getOutputData(0) : QSharedPointer<DataObject>();
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    // 1) OpencvDefectNode：成功后失败清缺陷读数/对齐回显/输出并写原因
    {
        QTemporaryDir dir;
        check(dir.isValid(), QStringLiteral("缺陷检测：临时目录不可用"));
        cv::Mat golden(40, 40, CV_8UC1, cv::Scalar(40));
        cv::rectangle(golden, cv::Rect(10, 10, 16, 16), cv::Scalar(200), cv::FILLED);
        const QString goldenPath = dir.filePath(QStringLiteral("golden.png"));
        check(cv::imwrite(goldenPath.toStdString(), golden), QStringLiteral("缺陷检测：黄金图落盘失败"));
        OpencvDefectNode node;
        node.init();
        node.setParam(QStringLiteral("goldenPath"), goldenPath);
        node.setParam(QStringLiteral("trainGolden"), false);
        node.setParam(QStringLiteral("alignMode"), 0);
        node.setParam(QStringLiteral("edgeGuard"), 0);
        node.setInputData(0, makeImage(golden));
        check(node.execute(), QStringLiteral("缺陷检测：与黄金图相同应成功"));
        check(node.getParam(QStringLiteral("defectCount")).toInt() == 0
                  && qAbs(node.getParam(QStringLiteral("defectArea")).toDouble()) < 1e-9
                  && node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getOutputData(1),
              QStringLiteral("缺陷检测：无缺陷轮读数/输出不符"));
        node.setInputData(0, makeFourChannel(40, 40));
        check(!node.execute()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("通道"))
                  && node.getParam(QStringLiteral("defectCount")).toInt() == 0
                  && qAbs(node.getParam(QStringLiteral("defectArea")).toDouble()) < 1e-9
                  && !node.getParam(QStringLiteral("alignApplied")).toBool()
                  && qAbs(node.getParam(QStringLiteral("alignDx")).toDouble()) < 1e-9
                  && !node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getOutputData(0) && !node.getOutputData(1),
              QStringLiteral("缺陷检测：4 通道必须失败清读数/回显/输出，原因=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        node.setInputData(0, makeImage(golden));
        node.setParam(QStringLiteral("goldenPath"),
                      dir.filePath(QStringLiteral("missing_golden.png")));
        check(!node.execute()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("黄金图"))
                  && node.getParam(QStringLiteral("trainStatus")).toString().contains(
                      QStringLiteral("加载失败"))
                  && node.getParam(QStringLiteral("defectCount")).toInt() == 0
                  && qAbs(node.getParam(QStringLiteral("defectArea")).toDouble()) < 1e-9
                  && !node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getOutputData(0) && !node.getOutputData(1),
              QStringLiteral("缺陷检测：黄金图加载失败必须写原因且不残留输出，原因=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));

        // 掩膜作用域：差异图会被掩膜收窄；全黑掩膜应把已检出的缺陷全部抑制。
        // 40×40 背景 40，黄金图中央 16×16 亮块；坏图在 (30,30) 加 8×8 暗块 ⇒ 差异 64 像素。
        node.setParam(QStringLiteral("goldenPath"), goldenPath);
        node.setParam(QStringLiteral("morphSize"), 1);   // 不做形态学开运算：差异面积即 8×8 真值
        cv::Mat bad = golden.clone();
        cv::rectangle(bad, cv::Rect(30, 30, 8, 8), cv::Scalar(10), cv::FILLED);
        node.setInputData(0, makeImage(bad));
        const bool badOk = node.execute();
        const int badCount = node.getParam(QStringLiteral("defectCount")).toInt();
        const double badArea = node.getParam(QStringLiteral("defectArea")).toDouble();
        check(!badOk && badCount == 1 && qAbs(badArea - 64.0) < 1e-9
                  && node.getOutputData(1),
              QStringLiteral("缺陷检测：8×8 差异应检出 1 个、64 像素（判 NG 但保留结果），实际 执行=%1 数量=%2 面积=%3")
                  .arg(badOk).arg(badCount).arg(badArea));
        QImage blackMask(40, 40, QImage::Format_Grayscale8);
        blackMask.fill(0);
        node.setEditMask(blackMask);
        const bool maskedOk = node.execute();
        const int maskedCount = node.getParam(QStringLiteral("defectCount")).toInt();
        const double maskedArea = node.getParam(QStringLiteral("defectArea")).toDouble();
        check(maskedOk && maskedCount == 0 && qAbs(maskedArea) < 1e-9,
              QStringLiteral("缺陷检测：全黑掩膜应抑制全部缺陷，实际 执行=%1 数量=%2 面积=%3")
                  .arg(maskedOk).arg(maskedCount).arg(maskedArea));
        node.clearEditMask();
    }

    // 2) AnomalyDetectNode：4 通道与坏基线失败清读数/对齐回显/输出并写原因
    {
        AnomalyDetectNode node;
        node.init();
        node.setInputData(0, makeFourChannel(32, 32));
        check(!node.execute()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("通道"))
                  && node.getParam(QStringLiteral("anomalyCount")).toInt() == 0
                  && qAbs(node.getParam(QStringLiteral("anomalyArea")).toDouble()) < 1e-9
                  && qAbs(node.getParam(QStringLiteral("scoreMax")).toDouble()) < 1e-9
                  && qAbs(node.getParam(QStringLiteral("scoreMean")).toDouble()) < 1e-9
                  && node.getParam(QStringLiteral("sampleCount")).toInt() == 0
                  && !node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getOutputData(0) && !node.getOutputData(1),
              QStringLiteral("异常检测：4 通道必须失败清读数/回显/输出，原因=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        QTemporaryDir dir;
        check(dir.isValid(), QStringLiteral("异常检测：临时目录不可用"));
        node.setParam(QStringLiteral("trainMode"), 0);
        node.setParam(QStringLiteral("baselinePath"),
                      dir.filePath(QStringLiteral("missing_baseline.bin")));
        node.setInputData(0, makeImage(cv::Mat(32, 32, CV_8UC1, cv::Scalar(80))));
        check(!node.execute()
                  && !node.getParam(QStringLiteral("baselineStatus")).toString().isEmpty()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("异常检测"))
                  && node.getParam(QStringLiteral("anomalyCount")).toInt() == 0
                  && node.getParam(QStringLiteral("sampleCount")).toInt() == 0
                  && !node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getOutputData(0) && !node.getOutputData(1),
              QStringLiteral("异常检测：基线加载失败必须写原因且清读数/输出，基线=%1 原因=%2")
                  .arg(node.getParam(QStringLiteral("baselineStatus")).toString(),
                       node.getParam(QStringLiteral("lastError")).toString()));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-054 位置修正/坐标变换/距离族：真值、非有限参数守卫、失败清输出与原因。
void NodeExecuteSmokeTest::positionTransformAndDistanceFiniteGuards()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    // 1) 位置修正：90° 旋转真值，原始 NaN 参数守卫，失败清输出
    {
        PositionCorrectNode node;
        node.init();
        node.setInputData(0, makeImage(cv::Mat(16, 16, CV_8UC1, cv::Scalar(90))));
        node.setParam(QStringLiteral("srcX"), 100.0);
        node.setParam(QStringLiteral("srcY"), 100.0);
        node.setParam(QStringLiteral("angle"), 90.0);
        node.setParam(QStringLiteral("scale"), 1.0);
        node.setParam(QStringLiteral("offsetX"), 0.0);
        node.setParam(QStringLiteral("offsetY"), 0.0);
        check(node.execute(), QStringLiteral("位置修正：合法参数应成功"));
        const auto ptObj = node.getOutputData(1);
        const QPointF pt = ptObj ? ptObj->getPoint() : QPointF(1e9, 1e9);
        check(ptObj && qAbs(pt.x() + 100.0) < 1e-6 && qAbs(pt.y() - 100.0) < 1e-6
                  && node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("correctNote")).toString().isEmpty(),
              QStringLiteral("位置修正：90° 旋转应为 (-100,100)，实际=(%1,%2)")
                  .arg(pt.x()).arg(pt.y()));
        RawParamAccessNode<PositionCorrectNode> raw;
        raw.init();
        raw.setRawInputImage(makeImage(cv::Mat(16, 16, CV_8UC1, cv::Scalar(90))));
        raw.setRawParam(QStringLiteral("srcX"), 100.0);
        raw.setRawParam(QStringLiteral("srcY"), 100.0);
        raw.setRawParam(QStringLiteral("srcX"), std::numeric_limits<double>::quiet_NaN());
        raw.run(false);
        check(raw.getParam(QStringLiteral("correctNote")).toString().contains(
                  QStringLiteral("有限数"))
                  && !raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && raw.getOutputData(1).isNull() && raw.getOutputData(2).isNull(),
              QStringLiteral("位置修正：NaN 参数必须失败清输出，原因=%1")
                  .arg(raw.getParam(QStringLiteral("correctNote")).toString()));
    }

    // 2) 坐标系变换：仿射真值、Inf 矩阵守卫、失败清输出
    {
        CoordinateTransformNode node;
        node.init();
        node.setInputData(0, makeImage(cv::Mat(16, 16, CV_8UC1, cv::Scalar(90))));
        node.setParam(QStringLiteral("x"), 4.0);
        node.setParam(QStringLiteral("y"), 6.0);
        node.setParam(QStringLiteral("m11"), 2.0);
        node.setParam(QStringLiteral("m12"), 0.0);
        node.setParam(QStringLiteral("m13"), 10.0);
        node.setParam(QStringLiteral("m21"), 0.0);
        node.setParam(QStringLiteral("m22"), 3.0);
        node.setParam(QStringLiteral("m23"), -5.0);
        check(node.execute(), QStringLiteral("坐标系变换：合法参数应成功"));
        const auto ptObj = node.getOutputData(1);
        const QPointF pt = ptObj ? ptObj->getPoint() : QPointF(1e9, 1e9);
        check(ptObj && qAbs(pt.x() - 18.0) < 1e-6 && qAbs(pt.y() - 13.0) < 1e-6
                  && node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("transformNote")).toString().isEmpty(),
              QStringLiteral("坐标系变换：应为 (18,13)，实际=(%1,%2)")
                  .arg(pt.x()).arg(pt.y()));
        RawParamAccessNode<CoordinateTransformNode> raw;
        raw.init();
        raw.setRawInputImage(makeImage(cv::Mat(16, 16, CV_8UC1, cv::Scalar(90))));
        raw.setRawParam(QStringLiteral("x"), 4.0);
        raw.setRawParam(QStringLiteral("y"), 6.0);
        raw.setRawParam(QStringLiteral("m11"), std::numeric_limits<double>::infinity());
        raw.run(false);
        check(raw.getParam(QStringLiteral("transformNote")).toString().contains(
                  QStringLiteral("有限数"))
                  && !raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && raw.getOutputData(1).isNull() && raw.getOutputData(2).isNull(),
              QStringLiteral("坐标系变换：Inf 矩阵参数必须失败清输出，原因=%1")
                  .arg(raw.getParam(QStringLiteral("transformNote")).toString()));
    }

    // 3) 距离节点：显式两点真值 50、4 通道原因、NaN 坐标守卫与失败清读数/输出
    {
        DistanceNode node;
        node.init();
        node.setInputData(0, makeImage(cv::Mat(32, 32, CV_8UC1, cv::Scalar(80))));
        node.setParam(QStringLiteral("useImageDiag"), false);
        node.setParam(QStringLiteral("row1"), 0.0);
        node.setParam(QStringLiteral("col1"), 0.0);
        node.setParam(QStringLiteral("row2"), 30.0);
        node.setParam(QStringLiteral("col2"), 40.0);
        check(node.execute()
                  && qAbs(node.getParam(QStringLiteral("distancePixel")).toDouble() - 50.0) < 1e-9
                  && node.getOutputData(1)
                  && qAbs(node.getOutputData(1)->getData().toDouble() - 50.0) < 1e-9,
              QStringLiteral("距离节点：两点 (0,0)-(30,40) 应为 50，实际=%1")
                  .arg(node.getParam(QStringLiteral("distancePixel")).toDouble()));
        RawParamAccessNode<DistanceNode> raw;
        raw.init();
        raw.setRawInputImage(makeImage(cv::Mat(32, 32, CV_8UC1, cv::Scalar(80))));
        raw.setRawParam(QStringLiteral("useImageDiag"), false);
        raw.setRawParam(QStringLiteral("row1"), 0.0);
        raw.setRawParam(QStringLiteral("col1"), 0.0);
        raw.setRawParam(QStringLiteral("row2"), 30.0);
        raw.setRawParam(QStringLiteral("col2"), 40.0);
        raw.run(false);
        check(qAbs(raw.getParam(QStringLiteral("distancePixel")).toDouble() - 50.0) < 1e-9
                  && raw.getOutputData(1),
              QStringLiteral("距离节点：直接 run 显式两点真值应为 50"));
        raw.setRawParam(QStringLiteral("row2"), std::numeric_limits<double>::quiet_NaN());
        raw.run(false);
        check(raw.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("有限数"))
                  && !raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && qAbs(raw.getParam(QStringLiteral("distancePixel")).toDouble()) < 1e-9
                  && raw.getOutputData(0).isNull() && raw.getOutputData(1).isNull(),
              QStringLiteral("距离节点：NaN 坐标必须失败清读数/输出，原因=%1")
                  .arg(raw.getParam(QStringLiteral("lastError")).toString()));
        ChannelMergeNode merge;
        merge.init();
        for (int i = 0; i < 4; ++i)
            merge.setInputData(i, makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(30 + i * 20))));
        check(merge.execute(), QStringLiteral("距离节点：4 通道测试图合成失败"));
        node.setInputData(0, merge.getOutputData(0));
        check(!node.execute()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("通道"))
                  && qAbs(node.getParam(QStringLiteral("distancePixel")).toDouble()) < 1e-9
                  && !node.getOutputData(0) && !node.getOutputData(1),
              QStringLiteral("距离节点：空矩阵/4 通道必须失败并清读数/输出，原因=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-054 DNN 分类/检测与流水线计数的失败守卫：缺模型/缺输入/4 通道/非法计数线写原因并清读数输出。
void NodeExecuteSmokeTest::dnnAndCountingFamilyFailureGuards()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    auto makeFourChannel = [&makeImage](int w, int h) {
        ChannelMergeNode merge;
        merge.init();
        for (int i = 0; i < 4; ++i)
            merge.setInputData(i, makeImage(cv::Mat(h, w, CV_8UC1, cv::Scalar(30 + i * 20))));
        return merge.execute() ? merge.getOutputData(0) : QSharedPointer<DataObject>();
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };
    const auto image = makeImage(cv::Mat(32, 32, CV_8UC1, cv::Scalar(80)));

    // 1) DNN 分类：缺模型写原因清读数/输出；直接 run 前预置旧读数也必须被复位
    {
        DnnInferNode node;
        node.init();
        node.setInputData(0, image);
        check(!node.execute()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("ONNX"))
                  && node.getParam(QStringLiteral("topClass")).toInt() == -1
                  && qAbs(node.getParam(QStringLiteral("topConfidence")).toDouble()) < 1e-9
                  && node.getParam(QStringLiteral("topClassName")).toString().isEmpty()
                  && node.getParam(QStringLiteral("topKClasses")).toString().isEmpty()
                  && !node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getOutputData(0) && !node.getOutputData(1),
              QStringLiteral("DNN 分类：缺模型必须失败清读数/输出，原因=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        RawParamAccessNode<DnnInferNode> raw;
        raw.init();
        raw.setRawParam(QStringLiteral("topClass"), 5);
        raw.setRawParam(QStringLiteral("topConfidence"), 0.8);
        raw.setRawParam(QStringLiteral("topClassName"), QStringLiteral("stale"));
        raw.setRawParam(QStringLiteral("topKClasses"), QStringLiteral("stale"));
        raw.setRawInputImage(image);
        raw.run(false);
        check(raw.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("ONNX"))
                  && raw.getParam(QStringLiteral("topClass")).toInt() == -1
                  && qAbs(raw.getParam(QStringLiteral("topConfidence")).toDouble()) < 1e-9
                  && raw.getParam(QStringLiteral("topClassName")).toString().isEmpty()
                  && raw.getParam(QStringLiteral("topKClasses")).toString().isEmpty()
                  && !raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && raw.getOutputData(0).isNull() && raw.getOutputData(1).isNull(),
              QStringLiteral("DNN 分类：直接 run 缺模型也不得残留旧读数/输出，原因=%1")
                  .arg(raw.getParam(QStringLiteral("lastError")).toString()));
        RawParamAccessNode<DnnInferNode> rawNoInput;
        rawNoInput.init();
        rawNoInput.run(false);
        check(rawNoInput.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("缺少输入图像"))
                  && !rawNoInput.getParam(QStringLiteral("moduleStatus")).toBool()
                  && rawNoInput.getOutputData(0).isNull() && rawNoInput.getOutputData(1).isNull(),
              QStringLiteral("DNN 分类：直接 run 缺输入必须先报缺图并清输出，原因=%1")
                  .arg(rawNoInput.getParam(QStringLiteral("lastError")).toString()));
    }

    // 2) DNN 检测：缺模型写原因清 detCount/输出；直接 run 预置旧 detCount 也复位
    {
        DnnDetectNode node;
        node.init();
        node.setInputData(0, image);
        check(!node.execute()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("ONNX"))
                  && node.getParam(QStringLiteral("detCount")).toInt() == 0
                  && !node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getOutputData(0) && !node.getOutputData(1)
                  && !node.getOutputData(2) && !node.getOutputData(3),
              QStringLiteral("DNN 检测：缺模型必须失败清读数/输出，原因=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        RawParamAccessNode<DnnDetectNode> raw;
        raw.init();
        raw.setRawParam(QStringLiteral("detCount"), 7);
        raw.setRawInputImage(image);
        raw.run(false);
        check(raw.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("ONNX"))
                  && raw.getParam(QStringLiteral("detCount")).toInt() == 0
                  && !raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && raw.getOutputData(1).isNull() && raw.getOutputData(2).isNull()
                  && raw.getOutputData(3).isNull(),
              QStringLiteral("DNN 检测：直接 run 缺模型也不得残留旧读数/输出，原因=%1")
                  .arg(raw.getParam(QStringLiteral("lastError")).toString()));
        RawParamAccessNode<DnnDetectNode> rawNoInput;
        rawNoInput.init();
        rawNoInput.run(false);
        check(rawNoInput.getParam(QStringLiteral("lastError")).toString().contains(
                  QStringLiteral("缺少输入图像"))
                  && rawNoInput.getParam(QStringLiteral("detCount")).toInt() == 0
                  && !rawNoInput.getParam(QStringLiteral("moduleStatus")).toBool()
                  && rawNoInput.getOutputData(1).isNull() && rawNoInput.getOutputData(2).isNull()
                  && rawNoInput.getOutputData(3).isNull(),
              QStringLiteral("DNN 检测：直接 run 缺输入必须先报缺图并清输出，原因=%1")
                  .arg(rawNoInput.getParam(QStringLiteral("lastError")).toString()));
    }

    // 3) 流水线计数：4 通道/退化计数线/缺模型失败时本帧新增与在跟归零、清输出、note 说明未完成
    {
        ObjectCountingNode node;
        node.init();
        node.setParam(QStringLiteral("modelPath"), QString());
        node.setParam(QStringLiteral("lineA_x"), 10);
        node.setParam(QStringLiteral("lineA_y"), 10);
        node.setParam(QStringLiteral("lineB_x"), 90);
        node.setParam(QStringLiteral("lineB_y"), 10);
        node.setInputData(0, makeFourChannel(32, 32));
        check(!node.execute()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("通道"))
                  && node.getParam(QStringLiteral("addedThisFrame")).toInt() == 0
                  && node.getParam(QStringLiteral("activeTracks")).toInt() == 0
                  && node.getParam(QStringLiteral("countNote")).toString().contains(
                      QStringLiteral("本帧未完成"))
                  && !node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getOutputData(0) && !node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("流水线计数：4 通道必须失败清输出并说明通道，原因=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        node.setInputData(0, image);
        check(!node.execute()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("未配置 YOLO"))
                  && node.getParam(QStringLiteral("addedThisFrame")).toInt() == 0
                  && node.getParam(QStringLiteral("activeTracks")).toInt() == 0
                  && node.getParam(QStringLiteral("countNote")).toString().contains(
                      QStringLiteral("本帧未完成"))
                  && !node.getOutputData(0) && !node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("流水线计数：缺模型必须失败清本帧输出，原因=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        node.setParam(QStringLiteral("lineB_x"), 10);
        node.setParam(QStringLiteral("lineB_y"), 10);
        check(!node.execute()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("计数线长度"))
                  && node.getParam(QStringLiteral("addedThisFrame")).toInt() == 0
                  && node.getParam(QStringLiteral("activeTracks")).toInt() == 0
                  && node.getParam(QStringLiteral("countNote")).toString().contains(
                      QStringLiteral("本帧未完成"))
                  && !node.getOutputData(0) && !node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("流水线计数：退化计数线必须失败清本帧输出，原因=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-054 标定/测量族（N点/手眼/相机标定/卡尺/角度）失败清理纵切：
// 成功→失败轮不得残留上一轮读数；非有限参数不得被当成成功或写进读数；
// 无结果不得发布"valid=false/value=0"的 Measure/Number；判 NG 但结果有效仍保留输出。
void NodeExecuteSmokeTest::calibrationAndMeasurementFailureCleanup()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };
    const auto blank = makeImage(cv::Mat(64, 64, CV_8UC1, cv::Scalar(0)));

    // 1) N 点标定：成功→RMS 超限失败必须清统计读数；保存冲突同样清读数并说明项数；
    //    直接 run 无图早退也不得残留预置旧读数。
    {
        const double s = 0.05, deg = 20.0;
        const double th = deg * CV_PI / 180.0, c = std::cos(th), sn = std::sin(th);
        const QVector<QPointF> pixels = {QPointF(100, 80), QPointF(320, 90), QPointF(410, 260),
                                         QPointF(150, 300), QPointF(250, 180)};
        QStringList lines;
        for (const QPointF &p : pixels) {
            const double wx = s * c * p.x() - s * sn * p.y() + 12.5;
            const double wy = s * sn * p.x() + s * c * p.y() - 7.25;
            lines << QStringLiteral("%1,%2 %3,%4")
                         .arg(p.x()).arg(p.y()).arg(wx, 0, 'f', 6).arg(wy, 0, 'f', 6);
        }
        NPointCalibNode node;
        node.init();
        node.setParam(QStringLiteral("pointsText"), lines.join(QLatin1Char('\n')));
        node.setParam(QStringLiteral("saveName"), QString());
        node.setInputData(0, blank);
        check(node.execute(), QStringLiteral("N点标定：合法点对未成功，calibNote=%1")
                                  .arg(node.getParam(QStringLiteral("calibNote")).toString()));
        check(node.getParam(QStringLiteral("pointCount")).toInt() == 5
                  && node.getParam(QStringLiteral("rmsError")).toDouble() < 1e-3
                  && qAbs(node.getParam(QStringLiteral("scaleX")).toDouble() - s) < 1e-3
                  && qAbs(node.getParam(QStringLiteral("rotationDeg")).toDouble() - deg) < 0.01,
              QStringLiteral("N点标定：成功轮统计读数不对（scaleX=%1 rot=%2 rms=%3）")
                  .arg(node.getParam(QStringLiteral("scaleX")).toDouble())
                  .arg(node.getParam(QStringLiteral("rotationDeg")).toDouble())
                  .arg(node.getParam(QStringLiteral("rmsError")).toDouble()));

        node.setParam(QStringLiteral("maxRmsError"), 1e-12);
        const bool ok = node.execute();
        check(!ok && !node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("N点标定：RMS 超限必须判红"));
        check(node.getParam(QStringLiteral("pointCount")).toInt() == 0
                  && node.getParam(QStringLiteral("rmsError")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("scaleX")).toDouble() == 0.0,
              QStringLiteral("N点标定：RMS 失败轮残留上一轮统计读数"));
        check(!node.getParam(QStringLiteral("calibNote")).toString().isEmpty(),
              QStringLiteral("N点标定：RMS 失败轮没有可读原因"));
        check(node.getOutputData(1).isNull(), QStringLiteral("N点标定：失败轮仍发布变换矩阵"));

        const QString key = QStringLiteral("c2smoke_np_conflict");
        CalibrationManager *cm = CalibrationManager::instance();
        cm->remove(key);
        cm->setHomography(key, QVector<double>{520, 518, 320, 240, -0.45, 0.12, 0.0015, -0.001, 0.0034});
        node.setParam(QStringLiteral("maxRmsError"), 0.0);
        node.setParam(QStringLiteral("saveName"), key);
        const bool conflictOk = node.execute();
        check(!conflictOk && node.getParam(QStringLiteral("rmsError")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("scaleX")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("calibNote")).toString().contains(QStringLiteral("6 项")),
              QStringLiteral("N点标定：保存冲突必须判红、清读数并说明项数，原因=%1")
                  .arg(node.getParam(QStringLiteral("calibNote")).toString()));
        cm->remove(key);

        RawParamAccessNode<NPointCalibNode> raw;
        raw.init();
        raw.setRawParam(QStringLiteral("pointCount"), 9);
        raw.setRawParam(QStringLiteral("rmsError"), 1.5);
        raw.setRawParam(QStringLiteral("scaleX"), 2.0);
        raw.run(false);
        check(raw.getParam(QStringLiteral("pointCount")).toInt() == 0
                  && raw.getParam(QStringLiteral("rmsError")).toDouble() == 0.0
                  && raw.getParam(QStringLiteral("scaleX")).toDouble() == 0.0
                  && !raw.getParam(QStringLiteral("calibNote")).toString().isEmpty(),
              QStringLiteral("N点标定：无图早退残留旧读数或没有原因"));
    }

    // 2) 手眼标定：成功→退化失败残差归 -1；直接 run 无图先报缺图并清残差。
    {
        const double deg = 20.0, th = deg * CV_PI / 180.0;
        const double c = std::cos(th), sn = std::sin(th);
        const QVector<QPointF> pixels = {QPointF(120, 90), QPointF(330, 110), QPointF(210, 300)};
        QStringList lines;
        for (const QPointF &p : pixels) {
            lines << QStringLiteral("%1,%2 %3,%4")
                         .arg(p.x()).arg(p.y())
                         .arg(c * p.x() - sn * p.y() + 30.0, 0, 'f', 6)
                         .arg(sn * p.x() + c * p.y() - 12.0, 0, 'f', 6);
        }
        HandEyeCalibNode node;
        node.init();
        node.setParam(QStringLiteral("pointsText"), lines.join(QLatin1Char('\n')));
        node.setParam(QStringLiteral("saveName"), QString());
        node.setInputData(0, blank);
        check(node.execute(), QStringLiteral("手眼标定：合法点对未成功，calibNote=%1")
                                  .arg(node.getParam(QStringLiteral("calibNote")).toString()));
        check(node.getParam(QStringLiteral("calibRmsPx")).toDouble() >= 0.0,
              QStringLiteral("手眼标定：成功轮未写 RMS 残差"));

        node.setParam(QStringLiteral("pointsText"),
                      QStringLiteral("10,10 1,1\n10,10 2,2"));
        check(!node.execute(), QStringLiteral("手眼标定：自相矛盾点对必须判红"));
        check(node.getParam(QStringLiteral("calibMaxResidualPx")).toDouble() == -1.0
                  && node.getParam(QStringLiteral("calibRmsPx")).toDouble() == -1.0,
              QStringLiteral("手眼标定：失败轮残留上一轮残差"));
        check(!node.getParam(QStringLiteral("calibNote")).toString().isEmpty(),
              QStringLiteral("手眼标定：失败轮没有可读原因"));
        check(node.getOutputData(1).isNull(), QStringLiteral("手眼标定：失败轮仍发布矩阵"));

        RawParamAccessNode<HandEyeCalibNode> raw;
        raw.init();
        raw.setRawParam(QStringLiteral("calibMaxResidualPx"), 3.0);
        raw.setRawParam(QStringLiteral("calibRmsPx"), 2.0);
        raw.run(false);
        check(raw.getParam(QStringLiteral("calibMaxResidualPx")).toDouble() == -1.0
                  && raw.getParam(QStringLiteral("calibRmsPx")).toDouble() == -1.0
                  && raw.getParam(QStringLiteral("calibNote")).toString().contains(
                      QStringLiteral("缺少输入图像")),
              QStringLiteral("手眼标定：无图早退残留残差或没有原因"));
    }

    // 3) 相机标定：无棋盘格失败必须清掉上一轮内参/误差/尺寸；缺图经 process() 同样清读数。
    {
        RawParamAccessNode<OpencvCalibNode> stale;
        stale.init();
        stale.setRawParam(QStringLiteral("calibrated"), true);
        stale.setRawParam(QStringLiteral("reprojectionError"), 0.42);
        stale.setRawParam(QStringLiteral("calibFx"), 500.0);
        stale.setRawParam(QStringLiteral("calibImageWidth"), 640);
        stale.setInputData(0, blank);
        check(!stale.execute(), QStringLiteral("相机标定：空白帧不得判成功"));
        check(!stale.getParam(QStringLiteral("calibrated")).toBool()
                  && stale.getParam(QStringLiteral("reprojectionError")).toDouble() == 0.0
                  && stale.getParam(QStringLiteral("calibFx")).toDouble() == 0.0
                  && stale.getParam(QStringLiteral("calibImageWidth")).toInt() == 0,
              QStringLiteral("相机标定：无棋盘格失败轮残留旧内参读数"));
        check(!stale.getParam(QStringLiteral("calibNote")).toString().isEmpty(),
              QStringLiteral("相机标定：无棋盘格失败轮没有可读原因"));

        RawParamAccessNode<OpencvCalibNode> noInput;
        noInput.init();
        noInput.setRawParam(QStringLiteral("calibFx"), 500.0);
        check(!noInput.execute()
                  && noInput.getParam(QStringLiteral("calibFx")).toDouble() == 0.0,
              QStringLiteral("相机标定：缺图时 process() 未清旧内参读数"));
    }

    // 4) 角度测量：90° 真值；退化保持端口 1 空/端口 2 数值 0；NaN/Inf 参数拒绝且读数保持有限。
    {
        OpencvAngleNode node;
        node.init();
        node.setParam(QStringLiteral("r1a"), 100.0);
        node.setParam(QStringLiteral("c1a"), 100.0);
        node.setParam(QStringLiteral("r1b"), 200.0);
        node.setParam(QStringLiteral("c1b"), 100.0);
        node.setParam(QStringLiteral("r2a"), 100.0);
        node.setParam(QStringLiteral("c2a"), 100.0);
        node.setParam(QStringLiteral("r2b"), 100.0);
        node.setParam(QStringLiteral("c2b"), 200.0);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && qAbs(node.getParam(QStringLiteral("angle")).toDouble() - 90.0) < 1e-6
                  && node.getOutputData(2)
                  && qAbs(node.getOutputData(2)->getData().toDouble() - 90.0) < 1e-6,
              QStringLiteral("角度测量：垂直两线真值不是 90°"));

        node.setParam(QStringLiteral("r1b"), 100.0);
        node.setParam(QStringLiteral("c1b"), 100.0);
        node.run(false);
        // 以下端口 2 的 0 值兼容口径仅针对直接 run() 探测；execute() 失败会统一清空全部输出
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getOutputData(1).isNull()
                  && node.getOutputData(2)
                  && node.getOutputData(2)->getData().toDouble() == 0.0
                  && node.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("线段")),
              QStringLiteral("角度测量：退化线段未判红/未保持兼容的 0 值端口/没有原因"));

        RawParamAccessNode<OpencvAngleNode> nanNode;
        nanNode.init();
        nanNode.setRawParam(QStringLiteral("c1b"),
                            std::numeric_limits<double>::quiet_NaN());
        nanNode.run(false);
        check(!nanNode.getParam(QStringLiteral("moduleStatus")).toBool()
                  && nanNode.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("非有限"))
                  && nanNode.getOutputData(1).isNull()
                  && nanNode.getOutputData(2)
                  && std::isfinite(nanNode.getOutputData(2)->getData().toDouble())
                  && std::isfinite(nanNode.getParam(QStringLiteral("line1Length")).toDouble()),
              QStringLiteral("角度测量：NaN 参数未被拒绝或写进了非有限读数"));

        RawParamAccessNode<OpencvAngleNode> infNode;
        infNode.init();
        infNode.setRawParam(QStringLiteral("r1b"),
                            std::numeric_limits<double>::infinity());
        infNode.run(false);
        check(!infNode.getParam(QStringLiteral("moduleStatus")).toBool()
                  && infNode.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("非有限"))
                  && std::isfinite(infNode.getParam(QStringLiteral("angle")).toDouble())
                  && std::isfinite(infNode.getParam(QStringLiteral("line1Length")).toDouble()),
              QStringLiteral("角度测量：Inf 参数被判成功或产出非有限读数"));

        RawParamAccessNode<OpencvAngleNode> staleAngle;
        staleAngle.init();
        staleAngle.setRawParam(QStringLiteral("angle"), 42.0);
        staleAngle.setRawParam(QStringLiteral("line1Length"), 7.0);
        check(!staleAngle.execute()
                  && staleAngle.getParam(QStringLiteral("angle")).toDouble() == 0.0
                  && staleAngle.getParam(QStringLiteral("line1Length")).toDouble() == 0.0,
              QStringLiteral("角度测量：缺图时 process() 未清旧读数"));
    }

    // 5) 卡尺：白带真值（宽度≈20）；成功→无结果必须失败并清读数/输出；
    //    判 NG 但结果有效仍保留端口输出；直接 run 无图先报缺图并清读数。
    {
        cv::Mat band(100, 100, CV_8UC1, cv::Scalar(0));
        band(cv::Rect(0, 40, 100, 20)).setTo(255);
        OpencvCaliperNode node;
        node.init();
        node.setParam(QStringLiteral("row1"), 50.0);
        node.setParam(QStringLiteral("col1"), 10.0);
        node.setParam(QStringLiteral("row2"), 50.0);
        node.setParam(QStringLiteral("col2"), 90.0);
        node.setParam(QStringLiteral("halfWidth"), 20);
        node.setParam(QStringLiteral("step"), 5.0);
        node.setParam(QStringLiteral("threshold"), 30.0);
        node.setParam(QStringLiteral("maxCount"), 1000);
        node.setParam(QStringLiteral("edgeMode"), 1);
        node.setInputData(0, makeImage(band));
        check(node.execute(), QStringLiteral("卡尺：白带应成功，原因=%1")
                                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        check(node.getParam(QStringLiteral("pairCount")).toInt() > 0
                  && qAbs(node.getParam(QStringLiteral("avgWidth")).toDouble() - 20.0) < 2.0
                  && node.getOutputData(1) && node.getOutputData(3),
              QStringLiteral("卡尺：边对宽度真值不对（pairs=%1 avg=%2）")
                  .arg(node.getParam(QStringLiteral("pairCount")).toInt())
                  .arg(node.getParam(QStringLiteral("avgWidth")).toDouble()));

        node.setInputData(0, makeImage(cv::Mat(100, 100, CV_8UC1, cv::Scalar(180))));
        check(!node.execute() && !node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("卡尺：无结果却判成功"));
        check(node.getParam(QStringLiteral("edgeCount")).toInt() == 0
                  && node.getParam(QStringLiteral("pairCount")).toInt() == 0
                  && node.getParam(QStringLiteral("avgWidth")).toDouble() == 0.0
                  && !node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("卡尺：无结果失败轮残留读数或没有原因"));
        check(node.getOutputData(1).isNull() && node.getOutputData(2).isNull()
                  && node.getOutputData(3).isNull(),
              QStringLiteral("卡尺：无结果仍发布 Measure/Number/边对端口"));

        node.setInputData(0, makeImage(band));
        node.setParam(QStringLiteral("numLimitEnable"), true);
        node.setParam(QStringLiteral("numLimitLow"), 0);
        node.setParam(QStringLiteral("numLimitHigh"), 1);
        check(!node.execute() && node.isResultNg()
                  && node.getOutputData(1) != nullptr
                  && node.getParam(QStringLiteral("judgeNote")).toString().contains(
                      QStringLiteral("数量判断失败")),
              QStringLiteral("卡尺：判 NG 但结果有效必须保留输出并写 judgeNote"));

        RawParamAccessNode<OpencvCaliperNode> raw;
        raw.init();
        raw.setRawParam(QStringLiteral("edgeCount"), 5);
        raw.setRawParam(QStringLiteral("avgWidth"), 1.5);
        raw.run(false);
        check(raw.getParam(QStringLiteral("edgeCount")).toInt() == 0
                  && raw.getParam(QStringLiteral("avgWidth")).toDouble() == 0.0
                  && raw.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("缺少输入图像"))
                  && raw.getOutputData(1).isNull() && raw.getOutputData(2).isNull()
                  && raw.getOutputData(3).isNull(),
              QStringLiteral("卡尺：无图早退残留旧读数/输出或没有原因"));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-051 掩膜作用域：滤波/增强族的编辑掩膜必须真的限制处理范围，而不是只写读数。
// 统一三条口径：全黑掩膜 ⇒ 输出与输入逐像素相同；半黑半白 ⇒ 黑半原样、白半确实被处理；
// 无掩膜 ⇒ 确实处理（与输入不同）。六个节点共用同一套断言，避免逐节点各写一份。
void NodeExecuteSmokeTest::editMaskScopesFilterFamily()
{
    struct Case {
        QString name;
        std::function<HalconNode *()> make;
        std::function<void(HalconNode *)> setup;
    };
    const QVector<Case> cases = {
        {QStringLiteral("模糊"), [] { return new BlurNode; }, {}},
        {QStringLiteral("中值滤波"), [] { return new MedianFilterNode; }, {}},
        {QStringLiteral("锐化"), [] { return new SharpenNode; },
         [](HalconNode *n) { n->setParam(QStringLiteral("sharpenStrength"), 200); }},
        {QStringLiteral("灰度拉伸"), [] { return new GrayStretchNode; }, {}},
        {QStringLiteral("对比度拉伸"), [] { return new ContrastStretchNode; },
         [](HalconNode *n) { n->setParam(QStringLiteral("contrastFactor"), 200); }},
        {QStringLiteral("直方图均衡"), [] { return new HistogramEqualizeNode; }, {}},
        {QStringLiteral("形态学"), [] { return new OpencvMorphNode; }, {}},
    };

    // 确定性伪随机纹理：每种滤波/增强都会改变它（棋盘格对中值滤波恰好不变，会误伤口径②）
    cv::Mat src(16, 16, CV_8UC1);
    cv::RNG rng(12345);
    rng.fill(src, cv::RNG::UNIFORM, 0, 256);

    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };
    auto outMat = [](HalconNode *node) -> cv::Mat {
        const auto obj = node->getOutputData(0);
        if (!obj || !obj->getHImage().IsInitialized())
            return cv::Mat();
        return OpencvUtil::himageToMat(obj->getHImage());
    };

    for (const Case &c : cases) {
        std::unique_ptr<HalconNode> node(c.make());
        node->init();
        if (c.setup)
            c.setup(node.get());

        // ① 全黑掩膜：所有像素都不参与 ⇒ 输出必须逐像素等于输入
        QImage black(16, 16, QImage::Format_Grayscale8);
        black.fill(0);
        node->setEditMask(black);
        feedImage(node.get(), OpencvUtil::matToHimage(src));
        check(node->execute(), c.name + QStringLiteral("：全黑掩膜轮必须成功"));
        const cv::Mat blackOut = outMat(node.get());
        check(!blackOut.empty() && blackOut.size() == src.size()
                  && cv::norm(blackOut, src, cv::NORM_INF) == 0.0,
              c.name + QStringLiteral("：全黑掩膜必须原样输出输入图"));

        // ② 无掩膜：确实做了处理（否则 ① 可能只是"恒等算子"的巧合）
        node->clearEditMask();
        feedImage(node.get(), OpencvUtil::matToHimage(src));
        check(node->execute(), c.name + QStringLiteral("：无掩膜轮必须成功"));
        const cv::Mat freeOut = outMat(node.get());
        check(!freeOut.empty() && cv::norm(freeOut, src, cv::NORM_INF) > 0.0,
              c.name + QStringLiteral("：无掩膜时必须真的处理（输出不得等于输入）"));

        // ③ 半黑半白：黑半保留原图，白半确实被处理
        QImage half(16, 16, QImage::Format_Grayscale8);
        half.fill(0);
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 8; ++x)
                half.scanLine(y)[x] = 255;
        node->setEditMask(half);
        feedImage(node.get(), OpencvUtil::matToHimage(src));
        check(node->execute(), c.name + QStringLiteral("：半掩膜轮必须成功"));
        const cv::Mat halfOut = outMat(node.get());
        bool rightKept = !halfOut.empty();
        bool leftProcessed = false;
        if (rightKept) {
            for (int y = 0; y < 16; ++y) {
                for (int x = 8; x < 16; ++x)
                    rightKept = rightKept && halfOut.at<uchar>(y, x) == src.at<uchar>(y, x);
                for (int x = 0; x < 8 && !leftProcessed; ++x)
                    leftProcessed = halfOut.at<uchar>(y, x) != src.at<uchar>(y, x);
            }
        }
        check(rightKept, c.name + QStringLiteral("：掩膜黑半必须保留原图像素"));
        check(leftProcessed, c.name + QStringLiteral("：掩膜白半必须被处理"));
    }
    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-054 直接 run() 失败→成功原因复位：卡尺/角度/相机标定/直线与圆拟合不得残留上一轮 lastError。
void NodeExecuteSmokeTest::directRunReasonResetForMeasureAndCalib()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    auto numberArray = [](const QVector<double> &values) {
        return QSharedPointer<DataObject>::create(DataObject::DataType::Array,
                                                  QVariant::fromValue(values));
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    // 1) 角度测量：NaN 失败 → 修复参数再次直接 run 成功，lastError 必须清空
    {
        RawParamAccessNode<OpencvAngleNode> raw;
        raw.init();
        raw.setRawParam(QStringLiteral("c1b"), std::numeric_limits<double>::quiet_NaN());
        raw.run(false);
        check(!raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !raw.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("角度测量：NaN 参数未失败或没有原因"));
        raw.setRawParam(QStringLiteral("c1b"), 100.0);
        raw.run(false);
        check(raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && raw.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("角度测量：失败后直接 run 成功仍残留 lastError=%1")
                  .arg(raw.getParam(QStringLiteral("lastError")).toString()));
    }

    // 2) 卡尺：无结果失败 → 白带有结果直接 run 成功，lastError 必须清空
    {
        cv::Mat band(100, 100, CV_8UC1, cv::Scalar(0));
        band(cv::Rect(0, 40, 100, 20)).setTo(255);
        RawParamAccessNode<OpencvCaliperNode> node;
        node.init();
        node.setRawParam(QStringLiteral("row1"), 50.0);
        node.setRawParam(QStringLiteral("col1"), 10.0);
        node.setRawParam(QStringLiteral("row2"), 50.0);
        node.setRawParam(QStringLiteral("col2"), 90.0);
        node.setRawParam(QStringLiteral("halfWidth"), 20);
        node.setRawParam(QStringLiteral("step"), 5.0);
        node.setRawParam(QStringLiteral("threshold"), 30.0);
        node.setRawParam(QStringLiteral("maxCount"), 1000);
        node.setRawParam(QStringLiteral("edgeMode"), 1);
        node.setRawInputImage(makeImage(cv::Mat(100, 100, CV_8UC1, cv::Scalar(180))));
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("卡尺：无结果直接 run 未失败或没有原因"));
        node.setRawInputImage(makeImage(band));
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("pairCount")).toInt() > 0
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("卡尺：失败后直接 run 成功仍残留 lastError=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
    }

    // 3) 相机标定：直接 run 前预置旧 lastError，缺图失败轮必须给出本轮原因；
    //    允许更 fail-closed 的实现把原因同时写入 lastError，只要求旧值不残留。
    {
        RawParamAccessNode<OpencvCalibNode> raw;
        raw.init();
        raw.setRawParam(QStringLiteral("lastError"), QStringLiteral("stale error"));
        raw.run(false);
        const QString calibNote = raw.getParam(QStringLiteral("calibNote")).toString();
        const QString lastError = raw.getParam(QStringLiteral("lastError")).toString();
        check(!raw.getParam(QStringLiteral("moduleStatus")).toBool()
                  && calibNote.contains(QStringLiteral("缺少输入图像"))
                  && (lastError.isEmpty()
                      || lastError.contains(QStringLiteral("缺少输入图像"))),
              QStringLiteral("相机标定：直接 run 缺图未清旧 lastError/未写 calibNote（note=%1, lastError=%2）")
                  .arg(calibNote, lastError));
    }

    // 4) 直线拟合：预置上一轮拟合读数，缺图直接 run 必须清读数并给原因；
    //    再订阅点集直接 run 成功，lastError 必须清空
    {
        QVector<double> xs, ys;
        for (int i = 0; i < 40; ++i) {
            xs.append(i * 2.0);
            ys.append(100.0);
        }
        RawParamAccessNode<OpencvFitLineNode> fit;
        fit.init();
        fit.setRawParam(QStringLiteral("fitAngle"), 45.0);
        fit.setRawParam(QStringLiteral("fitRow"), 100.0);
        fit.setRawParam(QStringLiteral("fitCol"), 200.0);
        fit.setRawParam(QStringLiteral("fitResidual"), 3.5);
        fit.setRawParam(QStringLiteral("fitStatus"), 1);
        fit.setRawParam(QStringLiteral("fitInputPoints"), QStringLiteral("200,100"));
        fit.run(false);
        check(!fit.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !fit.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && fit.getParam(QStringLiteral("fitAngle")).toDouble() == 0.0
                  && fit.getParam(QStringLiteral("fitRow")).toDouble() == 0.0
                  && fit.getParam(QStringLiteral("fitCol")).toDouble() == 0.0
                  && fit.getParam(QStringLiteral("fitResidual")).toDouble() == 0.0
                  && fit.getParam(QStringLiteral("fitStatus")).toInt() == 0
                  && fit.getParam(QStringLiteral("fitInputPoints")).toString().isEmpty(),
              QStringLiteral("直线拟合：缺图直接 run 未失败/残留上一轮拟合读数/没有原因"));
        fit.setParam(QStringLiteral("minPoints"), 5);
        fit.setParam(QStringLiteral("inputMode"), 1);
        fit.setInputData(OpencvFitLineNode::kPointXSlot, numberArray(xs));
        fit.setInputData(OpencvFitLineNode::kPointYSlot, numberArray(ys));
        fit.setInputBinding(OpencvFitLineNode::kPointXSlot, 42, 0);
        fit.setInputBinding(OpencvFitLineNode::kPointYSlot, 42, 0);
        fit.run(false);
        check(fit.getParam(QStringLiteral("moduleStatus")).toBool()
                  && fit.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("直线拟合：失败后直接 run 成功仍残留 lastError=%1")
                  .arg(fit.getParam(QStringLiteral("lastError")).toString()));
    }

    // 5) 圆拟合：预置上一轮拟合读数，缺图直接 run 必须清读数并给原因；
    //    再订阅圆点集直接 run 成功，lastError 必须清空
    {
        QVector<double> xs, ys;
        for (int i = 0; i < 40; ++i) {
            const double a = 2.0 * 3.14159265358979323846 * i / 40.0;
            xs.append(50.0 + 20.0 * std::cos(a));
            ys.append(50.0 + 20.0 * std::sin(a));
        }
        RawParamAccessNode<OpencvFitCircleNode> fit;
        fit.init();
        fit.setRawParam(QStringLiteral("fitRow"), 50.0);
        fit.setRawParam(QStringLiteral("fitCol"), 50.0);
        fit.setRawParam(QStringLiteral("fitRadius"), 20.0);
        fit.setRawParam(QStringLiteral("fitResidual"), 1.5);
        fit.setRawParam(QStringLiteral("fitStatus"), 1);
        fit.setRawParam(QStringLiteral("fitInputPoints"), QStringLiteral("50,50"));
        fit.run(false);
        check(!fit.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !fit.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && fit.getParam(QStringLiteral("fitRow")).toDouble() == 0.0
                  && fit.getParam(QStringLiteral("fitCol")).toDouble() == 0.0
                  && fit.getParam(QStringLiteral("fitRadius")).toDouble() == 0.0
                  && fit.getParam(QStringLiteral("fitResidual")).toDouble() == 0.0
                  && fit.getParam(QStringLiteral("fitStatus")).toInt() == 0
                  && fit.getParam(QStringLiteral("fitInputPoints")).toString().isEmpty(),
              QStringLiteral("圆拟合：缺图直接 run 未失败/残留上一轮拟合读数/没有原因"));
        fit.setParam(QStringLiteral("minPoints"), 10);
        fit.setParam(QStringLiteral("inputMode"), 1);
        fit.setInputData(OpencvFitCircleNode::kPointXSlot, numberArray(xs));
        fit.setInputData(OpencvFitCircleNode::kPointYSlot, numberArray(ys));
        fit.setInputBinding(OpencvFitCircleNode::kPointXSlot, 42, 0);
        fit.setInputBinding(OpencvFitCircleNode::kPointYSlot, 42, 0);
        fit.run(false);
        check(fit.getParam(QStringLiteral("moduleStatus")).toBool()
                  && fit.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("圆拟合：失败后直接 run 成功仍残留 lastError=%1")
                  .arg(fit.getParam(QStringLiteral("lastError")).toString()));
    }

    // 6) 畸变校正：直接 run 成功产出后，失败轮必须清旧图/输出端口/旧原因；
    //    再修复参数直接 run 成功，lastError 不得残留且重新产出
    {
        RawParamAccessNode<OpencvUndistortNode> node;
        node.init();
        node.setRawParam(QStringLiteral("intrinsicSource"), 1);
        node.setRawParam(QStringLiteral("fx"), 100.0);
        node.setRawParam(QStringLiteral("fy"), 100.0);
        node.setRawParam(QStringLiteral("cx"), 2.0);
        node.setRawParam(QStringLiteral("cy"), 2.0);
        cv::Mat src(5, 5, CV_8UC1, cv::Scalar(120));
        src.at<uchar>(2, 2) = 240;
        node.setRawInputImage(makeImage(src));
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getOutputImage().IsInitialized()
                  && node.getOutputData(1) != nullptr
                  && node.getParam(QStringLiteral("calibNote")).toString().isEmpty(),
              QStringLiteral("畸变校正：合法手填内参直接 run 未成功产出"));
        node.setRawParam(QStringLiteral("fx"), 0.0);
        node.run(false);
        const QString failNote = node.getParam(QStringLiteral("calibNote")).toString();
        const QString failLastError = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(1)
                  && failNote.contains(QStringLiteral("fx"))
                  && (failLastError.isEmpty() || failLastError.contains(QStringLiteral("fx"))),
              QStringLiteral("畸变校正：直接 run 失败轮残留旧图/输出端口或未写 calibNote（note=%1, lastError=%2）")
                  .arg(failNote, failLastError));
        node.setRawParam(QStringLiteral("lastError"), QStringLiteral("stale error"));
        node.setRawParam(QStringLiteral("fx"), 100.0);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getOutputImage().IsInitialized()
                  && node.getOutputData(1) != nullptr
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getParam(QStringLiteral("calibNote")).toString().isEmpty(),
              QStringLiteral("畸变校正：失败后直接 run 成功残留 lastError=%1 / calibNote=%2")
                  .arg(node.getParam(QStringLiteral("lastError")).toString(),
                       node.getParam(QStringLiteral("calibNote")).toString()));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-054 直接 run() 失败/缺图清场：OpenCV 日常算法族（灰度统计/自适应阈值/边缘/形态学/
// Blob/旋转）失败→成功不得残留 lastError；成功→缺图必须判红、写原因并清读数/输出。
void NodeExecuteSmokeTest::directRunReasonResetForOpencvFamily()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    auto makeFourChannel = [&makeImage](int w, int h) {
        ChannelMergeNode merge;
        merge.init();
        for (int i = 0; i < 4; ++i)
            merge.setInputData(i, makeImage(cv::Mat(h, w, CV_8UC1, cv::Scalar(30 + i * 20))));
        return merge.execute() ? merge.getOutputData(0) : QSharedPointer<DataObject>();
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    // 1) OpencvPixelStats：合法成功 → 4 通道失败清读数/端口 → 合法成功清 lastError →
    //    缺图直接 run 判红写原因并清读数/端口 → 再喂图成功清 lastError
    {
        cv::Mat grid(4, 4, CV_8UC1);
        for (int r = 0; r < grid.rows; ++r)
            for (int c = 0; c < grid.cols; ++c)
                grid.at<uchar>(r, c) = static_cast<uchar>(r * 4 + c);
        const auto validImage = makeImage(grid);
        RawParamAccessNode<OpencvPixelStatsNode> node;
        node.init();
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && qAbs(node.getParam(QStringLiteral("meanGray")).toDouble() - 7.5) < 1e-9
                  && node.getOutputData(1) && node.getOutputData(2) && node.getOutputData(3),
              QStringLiteral("灰度统计(OpenCV) 直接 run：合法输入应成功且无原因"));
        node.setRawInputImage(makeFourChannel(4, 4));
        node.run(false);
        const QString badReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !badReason.isEmpty()
                  && qAbs(node.getParam(QStringLiteral("minGray")).toDouble()) < 1e-9
                  && qAbs(node.getParam(QStringLiteral("maxGray")).toDouble()) < 1e-9
                  && qAbs(node.getParam(QStringLiteral("meanGray")).toDouble()) < 1e-9
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(1) && !node.getOutputData(2) && !node.getOutputData(3),
              QStringLiteral("灰度统计(OpenCV) 直接 run：4 通道失败未清读数/输出或未写原因（原因=%1）")
                  .arg(badReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString staleReason = node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && staleReason.isEmpty()
                  && node.getOutputData(1) && node.getOutputData(2) && node.getOutputData(3),
              QStringLiteral("灰度统计(OpenCV) 直接 run：失败→成功残留 lastError=%1 或未恢复输出")
                  .arg(staleReason));
        node.clearRawInputImage();
        node.run(false);
        const QString missingReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && missingReason.contains(QStringLiteral("输入图像"))
                  && qAbs(node.getParam(QStringLiteral("minGray")).toDouble()) < 1e-9
                  && qAbs(node.getParam(QStringLiteral("maxGray")).toDouble()) < 1e-9
                  && qAbs(node.getParam(QStringLiteral("meanGray")).toDouble()) < 1e-9
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(1) && !node.getOutputData(2) && !node.getOutputData(3),
              QStringLiteral("灰度统计(OpenCV) 直接 run：缺图未判红/未写原因/未清读数与输出（原因=%1）")
                  .arg(missingReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString afterMissingReason =
            node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && afterMissingReason.isEmpty()
                  && node.getOutputData(1) && node.getOutputData(2) && node.getOutputData(3),
              QStringLiteral("灰度统计(OpenCV) 直接 run：缺图→成功残留 lastError=%1 或未恢复输出")
                  .arg(afterMissingReason));
    }

    // 2) OpencvAdaptiveThreshold：合法成功（前景 9）→ 4 通道失败清读数/端口 → 成功清原因 →
    //    缺图直接 run 判红写原因并清前景计数/端口 → 再喂图成功清原因
    {
        cv::Mat src(15, 15, CV_8UC1, cv::Scalar(200));
        cv::rectangle(src, cv::Rect(6, 6, 3, 3), cv::Scalar(0), cv::FILLED);
        const auto validImage = makeImage(src);
        RawParamAccessNode<OpencvAdaptiveThresholdNode> node;
        node.init();
        node.setParam(QStringLiteral("direction"), 0);
        node.setParam(QStringLiteral("blockSize"), 9);
        node.setParam(QStringLiteral("offset"), 5);
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getParam(QStringLiteral("foregroundPixels")).toInt() == 9
                  && node.getOutputData(1) && node.getOutputData(2),
              QStringLiteral("自适应阈值 直接 run：合法输入应成功且前景 9、无原因"));
        node.setRawInputImage(makeFourChannel(15, 15));
        node.run(false);
        const QString badReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !badReason.isEmpty()
                  && node.getParam(QStringLiteral("foregroundPixels")).toInt() == 0
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("自适应阈值 直接 run：4 通道失败未清前景计数/输出或未写原因（原因=%1）")
                  .arg(badReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString staleReason = node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && staleReason.isEmpty()
                  && node.getParam(QStringLiteral("foregroundPixels")).toInt() == 9
                  && node.getOutputData(1) && node.getOutputData(2),
              QStringLiteral("自适应阈值 直接 run：失败→成功残留 lastError=%1 或未恢复前景/输出")
                  .arg(staleReason));
        node.clearRawInputImage();
        node.run(false);
        const QString missingReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && missingReason.contains(QStringLiteral("输入图像"))
                  && node.getParam(QStringLiteral("foregroundPixels")).toInt() == 0
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("自适应阈值 直接 run：缺图未判红/未写原因/未清前景或输出（原因=%1）")
                  .arg(missingReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString afterMissingReason =
            node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && afterMissingReason.isEmpty()
                  && node.getParam(QStringLiteral("foregroundPixels")).toInt() == 9
                  && node.getOutputData(1) && node.getOutputData(2),
              QStringLiteral("自适应阈值 直接 run：缺图→成功残留 lastError=%1 或未恢复前景/输出")
                  .arg(afterMissingReason));
    }

    // 3) OpencvEdge：合法成功（边缘像素 > 0）→ 4 通道失败清读数/端口 → 成功清原因 →
    //    缺图直接 run 判红写原因并清边缘计数/端口 → 再喂图成功清原因
    {
        cv::Mat src(15, 15, CV_8UC1, cv::Scalar(0));
        cv::rectangle(src, cv::Rect(4, 4, 7, 7), cv::Scalar(255), cv::FILLED);
        const auto validImage = makeImage(src);
        RawParamAccessNode<OpencvEdgeNode> node;
        node.init();
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getParam(QStringLiteral("edgePixels")).toInt() > 0
                  && node.getOutputData(1) && node.getOutputData(2),
              QStringLiteral("边缘检测(OpenCV) 直接 run：合法输入应成功且边缘像素>0、无原因"));
        node.setRawInputImage(makeFourChannel(15, 15));
        node.run(false);
        const QString badReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !badReason.isEmpty()
                  && node.getParam(QStringLiteral("edgePixels")).toInt() == 0
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("边缘检测(OpenCV) 直接 run：4 通道失败未清边缘计数/输出或未写原因（原因=%1）")
                  .arg(badReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString staleReason = node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && staleReason.isEmpty()
                  && node.getParam(QStringLiteral("edgePixels")).toInt() > 0
                  && node.getOutputData(1) && node.getOutputData(2),
              QStringLiteral("边缘检测(OpenCV) 直接 run：失败→成功残留 lastError=%1 或未恢复计数/输出")
                  .arg(staleReason));
        node.clearRawInputImage();
        node.run(false);
        const QString missingReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && missingReason.contains(QStringLiteral("输入图像"))
                  && node.getParam(QStringLiteral("edgePixels")).toInt() == 0
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("边缘检测(OpenCV) 直接 run：缺图未判红/未写原因/未清计数或输出（原因=%1）")
                  .arg(missingReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString afterMissingReason =
            node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && afterMissingReason.isEmpty()
                  && node.getParam(QStringLiteral("edgePixels")).toInt() > 0
                  && node.getOutputData(1) && node.getOutputData(2),
              QStringLiteral("边缘检测(OpenCV) 直接 run：缺图→成功残留 lastError=%1 或未恢复计数/输出")
                  .arg(afterMissingReason));
    }

    // 4) OpencvMorph：合法成功 → 4 通道失败清耗时/检测区域/输出 → 成功清原因 →
    //    缺图直接 run 判红写原因并清耗时/检测区域/输出 → 再喂图成功清原因
    {
        cv::Mat single(5, 5, CV_8UC1, cv::Scalar(0));
        single.at<uchar>(2, 2) = 255;
        const auto validImage = makeImage(single);
        RawParamAccessNode<OpencvMorphNode> node;
        node.init();
        node.setParam(QStringLiteral("morphType"), 0);
        node.setParam(QStringLiteral("morphShape"), 0);
        node.setParam(QStringLiteral("kernelWidth"), 3);
        node.setParam(QStringLiteral("kernelHeight"), 3);
        node.setParam(QStringLiteral("iterations"), 1);
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getOutputData(1) && node.getOutputImage().IsInitialized(),
              QStringLiteral("形态学 直接 run：合法输入应成功且产出图、无原因"));
        node.setRawInputImage(makeFourChannel(5, 5));
        node.run(false);
        const QString badReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !badReason.isEmpty()
                  && node.getParam(QStringLiteral("elapsedMs")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("roiCenterX")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("roiCenterY")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("roiWidth")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("roiHeight")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("roiAngle")).toDouble() == 0.0
                  && !node.getOutputImage().IsInitialized() && !node.getOutputData(1),
              QStringLiteral("形态学 直接 run：4 通道失败未清耗时/检测区域/输出或未写原因（原因=%1）")
                  .arg(badReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString staleReason = node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && staleReason.isEmpty()
                  && node.getOutputData(1) && node.getOutputImage().IsInitialized(),
              QStringLiteral("形态学 直接 run：失败→成功残留 lastError=%1 或未恢复输出")
                  .arg(staleReason));
        node.clearRawInputImage();
        node.run(false);
        const QString missingReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && missingReason.contains(QStringLiteral("输入图像"))
                  && node.getParam(QStringLiteral("elapsedMs")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("roiCenterX")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("roiCenterY")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("roiWidth")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("roiHeight")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("roiAngle")).toDouble() == 0.0
                  && !node.getOutputImage().IsInitialized() && !node.getOutputData(1),
              QStringLiteral("形态学 直接 run：缺图未判红/未写原因/未清耗时与检测区域/输出（原因=%1）")
                  .arg(missingReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString afterMissingReason =
            node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && afterMissingReason.isEmpty()
                  && node.getOutputData(1) && node.getOutputImage().IsInitialized(),
              QStringLiteral("形态学 直接 run：缺图→成功残留 lastError=%1 或未恢复输出")
                  .arg(afterMissingReason));
    }

    // 5) OpencvBlob：合法成功（2 个 Blob/面积 125）→ 4 通道失败清计数/面积数组/端口 →
    //    成功清原因 → 缺图直接 run 判红写原因并清计数/数组/端口 → 再喂图成功清原因
    {
        cv::Mat src(40, 40, CV_8UC1, cv::Scalar(0));
        cv::rectangle(src, cv::Rect(5, 5, 10, 10), cv::Scalar(255), cv::FILLED);
        cv::rectangle(src, cv::Rect(25, 25, 5, 5), cv::Scalar(255), cv::FILLED);
        const auto validImage = makeImage(src);
        RawParamAccessNode<OpencvBlobNode> node;
        node.init();
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getParam(QStringLiteral("blobCount")).toInt() == 2
                  && qAbs(node.getParam(QStringLiteral("totalBlobArea")).toDouble() - 125.0) < 1e-9
                  && node.getParam(QStringLiteral("blobAreas")).toString() == QStringLiteral("100,25")
                  && node.getOutputData(1) && node.getOutputData(2) && node.getOutputData(3)
                  && node.getOutputData(4),
              QStringLiteral("Blob分析(OpenCV) 直接 run：合法输入应成功且计数/面积真值、无原因"));
        node.setRawInputImage(makeFourChannel(40, 40));
        node.run(false);
        const QString badReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !badReason.isEmpty()
                  && node.getParam(QStringLiteral("blobCount")).toInt() == 0
                  && qAbs(node.getParam(QStringLiteral("totalBlobArea")).toDouble()) < 1e-9
                  && node.getParam(QStringLiteral("blobAreas")).toString().isEmpty()
                  && node.getParam(QStringLiteral("judgeReason")).toString().isEmpty()
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(1) && !node.getOutputData(2) && !node.getOutputData(3)
                  && !node.getOutputData(4),
              QStringLiteral("Blob分析(OpenCV) 直接 run：4 通道失败未清计数/数组/输出或未写原因（原因=%1）")
                  .arg(badReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString staleReason = node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && staleReason.isEmpty()
                  && node.getParam(QStringLiteral("blobCount")).toInt() == 2
                  && node.getOutputData(1) && node.getOutputData(2) && node.getOutputData(3)
                  && node.getOutputData(4),
              QStringLiteral("Blob分析(OpenCV) 直接 run：失败→成功残留 lastError=%1 或未恢复计数/输出")
                  .arg(staleReason));
        node.clearRawInputImage();
        node.run(false);
        const QString missingReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && missingReason.contains(QStringLiteral("输入图像"))
                  && node.getParam(QStringLiteral("blobCount")).toInt() == 0
                  && qAbs(node.getParam(QStringLiteral("totalBlobArea")).toDouble()) < 1e-9
                  && node.getParam(QStringLiteral("blobAreas")).toString().isEmpty()
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(1) && !node.getOutputData(2) && !node.getOutputData(3)
                  && !node.getOutputData(4),
              QStringLiteral("Blob分析(OpenCV) 直接 run：缺图未判红/未写原因/未清计数或输出（原因=%1）")
                  .arg(missingReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString afterMissingReason =
            node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && afterMissingReason.isEmpty()
                  && node.getParam(QStringLiteral("blobCount")).toInt() == 2
                  && node.getOutputData(1) && node.getOutputData(2) && node.getOutputData(3)
                  && node.getOutputData(4),
              QStringLiteral("Blob分析(OpenCV) 直接 run：缺图→成功残留 lastError=%1 或未恢复计数/输出")
                  .arg(afterMissingReason));
    }

    // 6) OpencvRotate：合法成功 → 4 通道失败清输出/端口 → 成功清原因 →
    //    缺图直接 run 判红写原因并清输出/端口 → 再喂图成功清原因
    {
        cv::Mat src(5, 5, CV_8UC1, cv::Scalar(0));
        src.at<uchar>(1, 2) = 255;
        const auto validImage = makeImage(src);
        RawParamAccessNode<OpencvRotateNode> node;
        node.init();
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getOutputData(1) && node.getOutputImage().IsInitialized(),
              QStringLiteral("图像旋转(OpenCV) 直接 run：合法输入应成功且产出图、无原因"));
        node.setRawInputImage(makeFourChannel(5, 5));
        node.run(false);
        const QString badReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !badReason.isEmpty()
                  && !node.getOutputImage().IsInitialized() && !node.getOutputData(1),
              QStringLiteral("图像旋转(OpenCV) 直接 run：4 通道失败未清输出或未写原因（原因=%1）")
                  .arg(badReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString staleReason = node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && staleReason.isEmpty()
                  && node.getOutputData(1) && node.getOutputImage().IsInitialized(),
              QStringLiteral("图像旋转(OpenCV) 直接 run：失败→成功残留 lastError=%1 或未恢复输出")
                  .arg(staleReason));
        node.clearRawInputImage();
        node.run(false);
        const QString missingReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && missingReason.contains(QStringLiteral("输入图像"))
                  && !node.getOutputImage().IsInitialized() && !node.getOutputData(1),
              QStringLiteral("图像旋转(OpenCV) 直接 run：缺图未判红/未写原因/未清输出（原因=%1）")
                  .arg(missingReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString afterMissingReason =
            node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && afterMissingReason.isEmpty()
                  && node.getOutputData(1) && node.getOutputImage().IsInitialized(),
              QStringLiteral("图像旋转(OpenCV) 直接 run：缺图→成功残留 lastError=%1 或未恢复输出")
                  .arg(afterMissingReason));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-051/OP-054 匹配族纵切：特征匹配/模板匹配直接 run() 的原因复位、缺图判红、早退清场，
// 以及「判 NG 但结果有效」语义不被清场破坏。
void NodeExecuteSmokeTest::directRunReasonResetForMatchFamily()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    auto makeFourChannel = [&makeImage](int w, int h) {
        ChannelMergeNode merge;
        merge.init();
        for (int i = 0; i < 4; ++i)
            merge.setInputData(i, makeImage(cv::Mat(h, w, CV_8UC1, cv::Scalar(30 + i * 20))));
        return merge.execute() ? merge.getOutputData(0) : QSharedPointer<DataObject>();
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    // 合成一张有足够角点的模板，并把同一块贴进场景（两条腿共用同一份真值）。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString tplPath = dir.filePath(QStringLiteral("match_tpl.png"));
    cv::Mat tpl(128, 128, CV_8UC1, cv::Scalar(20));
    {
        cv::RNG rng(20261219);
        for (int i = 0; i < 18; ++i) {
            const int x = rng.uniform(3, tpl.cols - 14);
            const int y = rng.uniform(3, tpl.rows - 14);
            const int w = rng.uniform(6, 13);
            const int h = rng.uniform(6, 13);
            const int g = rng.uniform(90, 250);
            if (i % 3 == 0)
                cv::circle(tpl, cv::Point(x, y), qMin(w, h) / 2, cv::Scalar(g), cv::FILLED);
            else if (i % 3 == 1)
                cv::rectangle(tpl, cv::Rect(x, y, w, h), cv::Scalar(g), cv::FILLED);
            else
                cv::line(tpl, cv::Point(x, y), cv::Point(x + w, y + h), cv::Scalar(g), 2);
        }
        cv::rectangle(tpl, cv::Rect(1, 1, tpl.cols - 2, tpl.rows - 2), cv::Scalar(240), 1);
    }
    cv::Mat scene(320, 320, CV_8UC1, cv::Scalar(10));
    tpl.copyTo(scene(cv::Rect(96, 96, tpl.cols, tpl.rows)));
    QVERIFY2(cv::imwrite(tplPath.toStdString(), tpl), "模板写盘失败");
    const auto validImage = makeImage(scene);

    // 1) OpencvFeatureMatch：成功 → 4 通道失败清读数/端口并写原因 → 成功清原因 →
    //    缺图直接 run 判红写原因并清读数/输出 → 再喂图成功清原因
    {
        RawParamAccessNode<OpencvFeatureMatchNode> node;
        node.init();
        node.setParam(QStringLiteral("templatePath"), tplPath);
        node.setParam(QStringLiteral("detector"), 0);
        node.setParam(QStringLiteral("matcher"), 0);
        node.setParam(QStringLiteral("minMatches"), 4);
        node.setParam(QStringLiteral("minInliers"), 3);
        node.setParam(QStringLiteral("minScore"), 0.1);
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getParam(QStringLiteral("matchScore")).toDouble() > 0.0
                  && node.getOutputData(1),
              QStringLiteral("特征匹配 直接 run：合法输入应成功且给出匹配结果、无原因（note=%1）")
                  .arg(node.getParam(QStringLiteral("matchNote")).toString()));
        node.setRawInputImage(makeFourChannel(320, 320));
        node.run(false);
        const QString badReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !badReason.isEmpty()
                  && node.getParam(QStringLiteral("matchRow")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("matchCol")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("matchScore")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("matchScale")).toDouble() == 1.0
                  && node.getParam(QStringLiteral("inlierCount")).toInt() == 0
                  && !node.getOutputData(1),
              QStringLiteral("特征匹配 直接 run：4 通道失败未清读数/端口或未写原因（原因=%1）")
                  .arg(badReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString staleReason = node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && staleReason.isEmpty()
                  && node.getParam(QStringLiteral("matchScore")).toDouble() > 0.0
                  && node.getOutputData(1),
              QStringLiteral("特征匹配 直接 run：失败→成功残留 lastError=%1 或未恢复结果")
                  .arg(staleReason));
        node.clearRawInputImage();
        node.run(false);
        const QString missingReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && missingReason.contains(QStringLiteral("输入图像"))
                  && node.getParam(QStringLiteral("matchRow")).toDouble() == 0.0
                  && node.getParam(QStringLiteral("matchScore")).toDouble() == 0.0
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(1),
              QStringLiteral("特征匹配 直接 run：缺图未判红/未写原因/未清读数与输出（原因=%1）")
                  .arg(missingReason));
        node.setRawInputImage(validImage);
        node.run(false);
        const QString afterMissingReason =
            node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && afterMissingReason.isEmpty()
                  && node.getParam(QStringLiteral("matchScore")).toDouble() > 0.0
                  && node.getOutputData(1),
              QStringLiteral("特征匹配 直接 run：缺图→成功残留 lastError=%1 或未恢复结果")
                  .arg(afterMissingReason));
        // 软 NG：内点下限调到不可能满足 ⇒ 判红但位姿读数仍有效，必须给出可读原因；
        // 条件恢复后成功轮原因清空。
        node.setParam(QStringLiteral("minInliers"), 1000);
        node.run(false);
        const QString softReason = node.getParam(QStringLiteral("lastError")).toString();
        const QString softNote = node.getParam(QStringLiteral("matchNote")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && softReason.contains(QStringLiteral("内点"))
                  && softNote.contains(QStringLiteral("内点"))
                  && node.getParam(QStringLiteral("matchScore")).toDouble() > 0.0
                  && node.getOutputData(1),
              QStringLiteral("特征匹配 直接 run：软 NG 未写原因或未保留位姿读数（reason=%1 note=%2）")
                  .arg(softReason, softNote));
        node.setParam(QStringLiteral("minInliers"), 3);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getParam(QStringLiteral("matchNote")).toString().isEmpty(),
              QStringLiteral("特征匹配 直接 run：软 NG→成功残留原因 lastError=%1 note=%2")
                  .arg(node.getParam(QStringLiteral("lastError")).toString(),
                       node.getParam(QStringLiteral("matchNote")).toString()));
    }

    // 特征匹配软 NG 的真实 execute() 路径：判 NG 但位姿结果有效必须保留输出并写原因，
    // 供执行器/下游按 isResultNg 口径使用；恢复阈值后复位 NG 标志与原因。
    {
        OpencvFeatureMatchNode execNode;
        execNode.init();
        execNode.setParam(QStringLiteral("templatePath"), tplPath);
        execNode.setParam(QStringLiteral("detector"), 0);
        execNode.setParam(QStringLiteral("matcher"), 0);
        execNode.setParam(QStringLiteral("minMatches"), 4);
        execNode.setParam(QStringLiteral("minInliers"), 3);
        execNode.setParam(QStringLiteral("minScore"), 0.1);
        execNode.setInputData(0, validImage);
        execNode.execute();
        check(execNode.getParam(QStringLiteral("moduleStatus")).toBool()
                  && execNode.getOutputData(1) && !execNode.isResultNg(),
              QStringLiteral("特征匹配 execute：合法输入应成功并给出结果"));
        execNode.setParam(QStringLiteral("minInliers"), 1000);
        execNode.execute();
        const QString execSoftReason = execNode.getParam(QStringLiteral("lastError")).toString();
        check(!execNode.getParam(QStringLiteral("moduleStatus")).toBool()
                  && execSoftReason.contains(QStringLiteral("内点"))
                  && execNode.getParam(QStringLiteral("matchScore")).toDouble() > 0.0
                  && execNode.getOutputData(1) && execNode.isResultNg(),
              QStringLiteral("特征匹配 execute：软 NG 必须保留位姿结果与 NG 标志（reason=%1）")
                  .arg(execSoftReason));
        execNode.setParam(QStringLiteral("minInliers"), 3);
        execNode.execute();
        check(execNode.getParam(QStringLiteral("moduleStatus")).toBool()
                  && execNode.getOutputData(1) && !execNode.isResultNg()
                  && execNode.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("特征匹配 execute：软 NG→成功未恢复状态/输出或残留原因"));
    }

    // 2) OpencvTemplateMatch：成功 → 无模板路径失败写原因清场 → 成功清原因 →
    //    缺图直接 run 判红写原因清场 → 再喂图成功；结果判断 NG 仍保留匹配结果与原因
    {
        RawParamAccessNode<OpencvTemplateMatchNode> node;
        node.init();
        node.setParam(QStringLiteral("templatePath"), tplPath);
        node.setParam(QStringLiteral("angleMin"), 0.0);
        node.setParam(QStringLiteral("angleMax"), 0.0);
        node.setParam(QStringLiteral("angleStep"), 1.0);
        node.setParam(QStringLiteral("scaleMin"), 1.0);
        node.setParam(QStringLiteral("scaleMax"), 1.0);
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getParam(QStringLiteral("matchStatus")).toInt() == 1
                  && node.getParam(QStringLiteral("matchCount")).toInt() >= 1
                  && node.getOutputData(1),
              QStringLiteral("模板匹配 直接 run：合法输入应成功且匹配状态有效、无原因（score=%1）")
                  .arg(node.getParam(QStringLiteral("matchScore")).toDouble()));
        node.setParam(QStringLiteral("templatePath"), QString());
        node.run(false);
        const QString badReason = node.getParam(QStringLiteral("lastError")).toString();
        const QString badTrain = node.getParam(QStringLiteral("trainStatus")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && badReason.contains(QStringLiteral("匹配模式需要设置模板文件路径"))
                  && badTrain.contains(QStringLiteral("匹配模式需要设置模板文件路径"))
                  && node.getParam(QStringLiteral("matchCount")).toInt() == 0
                  && node.getParam(QStringLiteral("matchList")).toString().isEmpty()
                  && !node.getOutputData(1),
              QStringLiteral("模板匹配 直接 run：无模板失败未写原因/未清匹配读数与端口"
                             "（lastError=%1 trainStatus=%2 count=%3）")
                  .arg(badReason)
                  .arg(badTrain)
                  .arg(node.getParam(QStringLiteral("matchCount")).toInt()));
        node.setParam(QStringLiteral("templatePath"), tplPath);
        node.run(false);
        const QString staleReason = node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && staleReason.isEmpty()
                  && node.getParam(QStringLiteral("matchCount")).toInt() >= 1
                  && node.getOutputData(1),
              QStringLiteral("模板匹配 直接 run：失败→成功残留 lastError=%1 或未恢复结果")
                  .arg(staleReason));
        node.clearRawInputImage();
        node.run(false);
        const QString missingReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && missingReason.contains(QStringLiteral("输入图像"))
                  && node.getParam(QStringLiteral("matchCount")).toInt() == 0
                  && node.getParam(QStringLiteral("matchList")).toString().isEmpty()
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(1),
              QStringLiteral("模板匹配 直接 run：缺图未判红/未写原因/未清读数与输出（原因=%1）")
                  .arg(missingReason));
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getParam(QStringLiteral("matchCount")).toInt() >= 1
                  && node.getOutputData(1),
              QStringLiteral("模板匹配 直接 run：缺图→成功未清原因或未恢复结果"));
        // 判 NG 但结果有效：结果判断条件不满足时保留匹配结果与端口，只把模块状态判红。
        node.setParam(QStringLiteral("resJudgeAngleEnable"), true);
        node.setParam(QStringLiteral("resJudgeAngleLow"), 10.0);
        node.setParam(QStringLiteral("resJudgeAngleHigh"), 20.0);
        node.run(false);
        const QString judgeReason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && judgeReason.contains(QStringLiteral("角度"))
                  && node.getParam(QStringLiteral("matchStatus")).toInt() == 1
                  && node.getParam(QStringLiteral("matchCount")).toInt() >= 1
                  && node.getOutputData(1),
              QStringLiteral("模板匹配 直接 run：结果判断 NG 未保留匹配结果/未写角度原因"
                             "（status=%1 matchStatus=%2 reason=%3）")
                  .arg(node.getParam(QStringLiteral("moduleStatus")).toBool())
                  .arg(node.getParam(QStringLiteral("matchStatus")).toInt())
                  .arg(judgeReason));
        node.setParam(QStringLiteral("resJudgeAngleEnable"), false);
        node.run(false);
        const QString afterJudgeReason = node.getParam(QStringLiteral("lastError")).toString();
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && afterJudgeReason.isEmpty()
                  && node.getParam(QStringLiteral("matchCount")).toInt() >= 1
                  && node.getOutputData(1),
              QStringLiteral("模板匹配 直接 run：判断恢复后残留 lastError=%1 或未恢复状态")
                  .arg(afterJudgeReason));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-054 文件写入节点直接 run()：原因复位、缺图/4 通道/写盘失败判红写原因、
// 上一轮保存路径不得残留。写盘成功腿把方案锚点指到临时目录，避免触碰工作区。
void NodeExecuteSmokeTest::writeFileDirectRunCleanup()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    auto makeFourChannel = [&makeImage](int w, int h) {
        ChannelMergeNode merge;
        merge.init();
        for (int i = 0; i < 4; ++i)
            merge.setInputData(i, makeImage(cv::Mat(h, w, CV_8UC1, cv::Scalar(30 + i * 20))));
        return merge.execute() ? merge.getOutputData(0) : QSharedPointer<DataObject>();
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString schemePath = dir.filePath(QStringLiteral("demo.vfp"));
    const QString outPath = dir.filePath(QStringLiteral("out.png"));
    // 已存在的目录作为写入目标：规范化后在方案内，但 imwrite 必然失败。
    const QString badPath = dir.filePath(QStringLiteral("as_dir"));
    QVERIFY(QDir().mkpath(badPath));
    const QString previousAnchor = ProjectPaths::currentSchemeFilePath();
    ProjectPaths::setCurrentSchemeFilePath(schemePath);
    struct AnchorRestore
    {
        QString prev;
        ~AnchorRestore() { ProjectPaths::setCurrentSchemeFilePath(prev); }
    } anchorRestore{previousAnchor};

    const auto validImage = makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(80)));
    RawParamAccessNode<WriteFileNode> node;
    node.init();
    node.setParam(QStringLiteral("filePath"), outPath);
    node.setRawInputImage(validImage);
    node.run(false);
    check(node.getParam(QStringLiteral("moduleStatus")).toBool()
              && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
              && node.getParam(QStringLiteral("lastSavedPath")).toString() == outPath
              && QFileInfo::exists(outPath)
              && node.getOutputImage().IsInitialized(),
          QStringLiteral("写入文件 直接 run：合法输入应成功落盘且无原因（saved=%1）")
              .arg(node.getParam(QStringLiteral("lastSavedPath")).toString()));
    node.setRawInputImage(makeFourChannel(8, 8));
    node.run(false);
    const QString badReason = node.getParam(QStringLiteral("lastError")).toString();
    check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
              && !badReason.isEmpty()
              && node.getParam(QStringLiteral("lastSavedPath")).toString().isEmpty()
              && !node.getOutputImage().IsInitialized(),
          QStringLiteral("写入文件 直接 run：4 通道失败未判红/未写原因/未清场（原因=%1）")
              .arg(badReason));
    // 目录不存在的写盘失败：必须判红并写原因，不能只清输出
    node.setParam(QStringLiteral("filePath"), badPath);
    node.setRawInputImage(validImage);
    node.run(false);
    const QString ioReason = node.getParam(QStringLiteral("lastError")).toString();
    check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
              && ioReason.contains(QStringLiteral("写入文件"))
              && node.getParam(QStringLiteral("lastSavedPath")).toString().isEmpty()
              && !node.getOutputImage().IsInitialized(),
          QStringLiteral("写入文件 直接 run：写盘失败未判红/未写原因/未清场（原因=%1）")
              .arg(ioReason));
    node.setParam(QStringLiteral("filePath"), outPath);
    node.run(false);
    const QString staleReason = node.getParam(QStringLiteral("lastError")).toString();
    check(node.getParam(QStringLiteral("moduleStatus")).toBool()
              && staleReason.isEmpty()
              && node.getParam(QStringLiteral("lastSavedPath")).toString() == outPath
              && node.getOutputImage().IsInitialized(),
          QStringLiteral("写入文件 直接 run：失败→成功残留 lastError=%1 或未恢复输出")
              .arg(staleReason));
    node.clearRawInputImage();
    node.run(false);
    const QString missingReason = node.getParam(QStringLiteral("lastError")).toString();
    check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
              && missingReason.contains(QStringLiteral("输入图像"))
              && node.getParam(QStringLiteral("lastSavedPath")).toString().isEmpty()
              && !node.getOutputImage().IsInitialized(),
          QStringLiteral("写入文件 直接 run：缺图未判红/未写原因/未清场（原因=%1）")
              .arg(missingReason));

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

// OP-054 通用图像运算节点直接 run()：缺图失败清状态/输出，失败→成功恢复 true 与原因清空。
void NodeExecuteSmokeTest::genericImageOpsDirectRunStatusCleanup()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };
    const auto validImage = makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(30)));

    auto verifyNode = [&](auto &node, const QString &name) {
        node.init();
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("输入图像"))
                  && !node.getOutputImage().IsInitialized(),
              name + QStringLiteral("：缺图直接 run 未判红/未写原因/未清输出"));
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getOutputImage().IsInitialized(),
              name + QStringLiteral("：失败→成功未恢复状态/输出或残留原因，lastError=%1")
                  .arg(node.getParam(QStringLiteral("lastError")).toString()));
        node.clearRawInputImage();
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().contains(
                      QStringLiteral("输入图像"))
                  && !node.getOutputImage().IsInitialized(),
              name + QStringLiteral("：成功→缺图失败残旧状态/输出"));
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && node.getOutputImage().IsInitialized(),
              name + QStringLiteral("：缺图失败→成功未恢复状态/输出或残留原因"));
    };

    RawParamAccessNode<ConvertImageNode> convert;
    verifyNode(convert, QStringLiteral("类型转换"));
    RawParamAccessNode<ImageDivNode> div;
    verifyNode(div, QStringLiteral("图像除法"));
    RawParamAccessNode<ImageSubNode> sub;
    verifyNode(sub, QStringLiteral("图像减法"));
    RawParamAccessNode<ImageInvertNode> invert;
    verifyNode(invert, QStringLiteral("图像求反"));

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

void NodeExecuteSmokeTest::cameraIoDirectRunFailureClearsStaleOutputs()
{
    // 相机IO控制自定义 run() 绕过基类失败清场：直接 run 失败轮不得残留上一轮三路输出。
    CameraIoNode node;
    node.init();
    auto staleBool = QSharedPointer<DataObject>::create(DataObject::DataType::Bool, QVariant(true));
    auto staleText = QSharedPointer<DataObject>::create(DataObject::DataType::String,
                                                        QVariant(QStringLiteral("旧值")));
    node.setOutputData(0, staleBool);
    node.setOutputData(1, staleBool);
    node.setOutputData(2, staleText);

    node.run(false);
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "未配置相机名必须判红");
    const QString reason = node.getParam(QStringLiteral("lastError")).toString();
    QVERIFY2(reason.contains(QStringLiteral("相机名")), qPrintable(reason));
    QVERIFY2(!node.getOutputData(0), "失败轮不得残留上一轮「值」输出");
    QVERIFY2(!node.getOutputData(1), "失败轮不得残留上一轮「成功」输出");
    QVERIFY2(!node.getOutputData(2), "失败轮不得残留上一轮「错误」输出");

    // execute() 路径同样清场/判红
    node.setOutputData(0, staleBool);
    node.setOutputData(1, staleBool);
    node.setOutputData(2, staleText);
    QVERIFY2(!node.execute(), "未配置相机名 execute 必须失败");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "execute 失败必须判红");
    QVERIFY2(!node.getOutputData(0) && !node.getOutputData(1) && !node.getOutputData(2),
             "execute 失败轮三路输出必须清空");
}

void NodeExecuteSmokeTest::conditionalScriptOutputDirectRunCleanup()
{
    auto makeImage = [](const cv::Mat &mat) {
        auto obj = QSharedPointer<DataObject>::create();
        obj->setHImage(OpencvUtil::matToHimage(mat));
        return obj;
    };
    const auto validImage = makeImage(cv::Mat(8, 8, CV_8UC1, cv::Scalar(30)));
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    // 条件判断：上一轮有图成功输出三路后，去掉输入图直接 run，三路分支端口不得残留旧图
    {
        RawParamAccessNode<ConditionalNode> node;
        node.init();
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getOutputData(0) && node.getOutputData(1) && node.getOutputData(2),
              QStringLiteral("条件判断：有输入图直接 run 应输出三路图像"));
        node.clearRawInputImage();
        node.run(false);
        check(!node.getOutputData(0) && !node.getOutputData(1) && !node.getOutputData(2),
              QStringLiteral("条件判断：无输入图直接 run 不得残留上一轮分支输出"));
        check(node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("条件判断：无输入图时条件求值本身仍成功应为 true"));
    }

    // 脚本执行：上一轮有输出后，脚本内容为空直接 run 失败必须清掉旧输出端口
    {
        RawParamAccessNode<ScriptNode> node;
        node.init();
        node.setOutputData(0, validImage);
        node.setRawParam(QStringLiteral("scriptContent"), QString());
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("脚本执行：空脚本必须判红"));
        check(!node.getOutputData(0),
              QStringLiteral("脚本执行：失败轮不得残留上一轮输出图像"));
        check(!node.getParam(QStringLiteral("lastOutput")).toString().isEmpty(),
              QStringLiteral("脚本执行：空脚本必须留下可见原因"));
    }

    // 输出图像：上一轮成功后，去掉输入图直接 run 失败必须清掉旧输出端口与旧图状态
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RawParamAccessNode<OutputImageNode> node;
        node.init();
        node.setParam(QStringLiteral("saveDir"), dir.path());
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getOutputImage().IsInitialized(),
              QStringLiteral("输出图像：有输入图直接 run 应成功并保留透传图"));

        node.setOutputData(0, validImage);   // 模拟上一轮遗留的输出端口
        node.clearRawInputImage();
        node.run(false);
        const QString reason = node.getParam(QStringLiteral("lastError")).toString();
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !reason.isEmpty()
                  && !node.getOutputImage().IsInitialized()
                  && !node.getOutputData(0),
              QStringLiteral("输出图像：缺图失败不得残留上一轮输出端口/图像/原因（原因=%1）")
                  .arg(reason));
    }

    // 循环与显示节点：直接 run 入口同样要清掉上一轮遗留输出端口
    {
        RawParamAccessNode<LoopNode> node;
        node.init();
        node.setOutputData(0, validImage);
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && node.getOutputImage().IsInitialized(),
              QStringLiteral("循环：直接 run 透传应成功并就绪"));
        check(!node.getOutputData(0),
              QStringLiteral("循环：直接 run 入口应清掉上一轮遗留端口输出"));
    }
    {
        RawParamAccessNode<DisplaySinkNode> node;
        node.init();
        node.setOutputData(0, validImage);
        node.setRawInputImage(validImage);
        node.run(false);
        check(node.getOutputImage().IsInitialized(),
              QStringLiteral("显示：直接 run 透传应就绪"));
        check(!node.getOutputData(0),
              QStringLiteral("显示：直接 run 入口应清掉上一轮遗留端口输出"));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

void NodeExecuteSmokeTest::remainingAlgorithmDirectRunClearsStaleImagePort()
{
    auto stale = QSharedPointer<DataObject>::create();
    stale->setType(DataObject::DataType::String);
    stale->setData(QStringLiteral("stale-output"));
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    // 坐标系变换：无输入图直接 run 失败时，端口 0 不得残留上一轮旧图/旧对象
    {
        RawParamAccessNode<CoordinateTransformNode> node;
        node.init();
        node.setOutputData(0, stale);
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("坐标系变换：无输入图必须判红"));
        check(!node.getParam(QStringLiteral("transformNote")).toString().isEmpty(),
              QStringLiteral("坐标系变换：失败轮必须留下可读原因"));
        check(!node.getOutputData(0),
              QStringLiteral("坐标系变换：失败轮不得残留上一轮端口 0 输出"));
    }

    // 目标跟踪：无输入图直接 run 失败时，端口 0 与子输出都必须清干净
    {
        RawParamAccessNode<OpencvTrackNode> node;
        node.init();
        node.setOutputData(0, stale);
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("目标跟踪：无输入图必须判红"));
        check(!node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("目标跟踪：失败轮必须留下可读原因"));
        check(!node.getOutputData(0) && !node.getOutputData(1),
              QStringLiteral("目标跟踪：失败轮不得残留上一轮输出端口"));
    }

    // DNN 目标检测：无输入图直接 run 失败时，端口 0 与检测子输出都必须清干净
    {
        RawParamAccessNode<DnnDetectNode> node;
        node.init();
        node.setOutputData(0, stale);
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
              QStringLiteral("DNN 目标检测：无输入图必须判红"));
        check(!node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
              QStringLiteral("DNN 目标检测：失败轮必须留下可读原因"));
        check(!node.getOutputData(0) && !node.getOutputData(1) && !node.getOutputData(2)
                  && !node.getOutputData(3),
              QStringLiteral("DNN 目标检测：失败轮不得残留上一轮输出端口"));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

void NodeExecuteSmokeTest::opencvDataDirectRunClearsStalePorts()
{
    auto stale = QSharedPointer<DataObject>::create();
    stale->setType(DataObject::DataType::String);
    stale->setData(QStringLiteral("stale-output"));
    QStringList failures;
    auto check = [&failures](bool cond, const QString &message) {
        if (!cond)
            failures << message;
    };

    // 二值化：缺输入图直接 run 判红，必须清掉上一轮遗留端口 0
    {
        RawParamAccessNode<OpencvThresholdNode> node;
        node.init();
        node.setOutputData(0, stale);
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && !node.getOutputData(0),
              QStringLiteral("二值化：失败轮必须判红、写原因并清端口 0"));
    }
    // ROI 裁剪：缺输入图直接 run 判红，端口 0 与子输出都必须清干净
    {
        RawParamAccessNode<OpencvCropNode> node;
        node.init();
        node.setOutputData(0, stale);
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && !node.getOutputData(0),
              QStringLiteral("ROI裁剪：失败轮必须判红、写原因并清端口 0"));
    }
    // 类型转换：缺输入图直接 run 判红并清端口 0
    {
        RawParamAccessNode<ConvertImageNode> node;
        node.init();
        node.setOutputData(0, stale);
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && !node.getOutputData(0),
              QStringLiteral("类型转换：失败轮必须判红、写原因并清端口 0"));
    }
    // 写入文件：缺输入图直接 run 判红并清端口 0
    {
        RawParamAccessNode<WriteFileNode> node;
        node.init();
        node.setOutputData(0, stale);
        node.run(false);
        check(!node.getParam(QStringLiteral("moduleStatus")).toBool()
                  && !node.getParam(QStringLiteral("lastError")).toString().isEmpty()
                  && !node.getOutputData(0),
              QStringLiteral("写入文件：失败轮必须判红、写原因并清端口 0"));
    }

    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));
}

QTEST_MAIN(NodeExecuteSmokeTest)
#include "node_execute_smoke_test.moc"
