#include "NodeRegistry.h"
#include <exception>
#include "AppLog.h"
#include "MvsImageSourceNode.h"
#include "HalconImageSourceNode.h"
#include "ColorConversionNode.h"
#include "ThresholdNode.h"
#include "BlurNode.h"
#include "DilateNode.h"
#include "ErodeNode.h"
#include "OpenNode.h"
#include "CloseNode.h"
#include "TopHatNode.h"
#include "BottomHatNode.h"
#include "RotateImageNode.h"
#include "TranslateImageNode.h"
#include "ResizeNode.h"
#include "MirrorNode.h"
#include "HistogramEqualizeNode.h"
#include "ContrastStretchNode.h"
#include "SharpenNode.h"
#include "GrayStretchNode.h"
#include "MedianFilterNode.h"
#include "ImageAddNode.h"
#include "ImageSubNode.h"
#include "ImageMulNode.h"
#include "ImageDivNode.h"
#include "ImageInvertNode.h"
#include "OtsuThresholdNode.h"
#include "DynThresholdNode.h"
#include "CropNode.h"
#include "ConvertImageNode.h"
#include "PixelStatsNode.h"
#include "CornerNode.h"
#include "EdgePointsNode.h"
#include "CaliperMeasureNode.h"
#include "FindLineNode.h"
#include "FindCircleNode.h"
#include "AngleMeasureNode.h"
#include "PointLineDistanceNode.h"
#include "PointCircleDistanceNode.h"
#include "DistanceMeasureNode.h"
#include "LineLineMeasureNode.h"
#include "LineCircleMeasureNode.h"
#include "CircleCircleMeasureNode.h"
#include "PositionCorrectNode.h"
#include "CoordinateTransformNode.h"
#include "DataCode2DNode.h"
#include "NPointCalibNode.h"
#include "CalibrationBoardNode.h"
#include "HandEyeCalibNode.h"
#include "BlobAnalysisNode.h"
#include "EdgeDetectionNode.h"
#include "TemplateMatchNode.h"
#include "CalibrationNode.h"
#include "OcrNode.h"
#include "BarcodeNode.h"
#include "DistanceNode.h"
#include "AreaNode.h"
#include "FitLineNode.h"
#include "FitCircleNode.h"
#include "ConditionalNode.h"
#include "LoopNode.h"
#include "DisplaySinkNode.h"
#include "WriteFileNode.h"
#include "OutputImageNode.h"
#include "ScriptNode.h"
#include "ReceiveDataNode.h"
#include "SendDataNode.h"
#include "ProtocolParseNode.h"
#include "FormatNode.h"
#include "FormulaNode.h"
#include "DelayNode.h"
#include "SubFlowNode.h"
#include "CounterNode.h"
#include "RecordNode.h"
#include "FilterNode.h"
#include "ClassifyNode.h"
#include "SortNode.h"
#include "OpencvThresholdNode.h"
#include "OpencvAdaptiveThresholdNode.h"
#include "OpencvAngleNode.h"
#include "DnnDetectNode.h"
#include "DnnSegmentNode.h"
#include "CameraIoNode.h"
#include "OpencvCropNode.h"
#include "OpencvImageArithNode.h"
#include "OpencvRotateNode.h"
#include "OpencvPixelStatsNode.h"
#include "OpencvBlobNode.h"
#include "OpencvMorphNode.h"
#include "OpencvEdgeNode.h"
#include "OpencvFitLineNode.h"
#include "OpencvFitCircleNode.h"
#include "OpencvTemplateMatchNode.h"
#include "OpencvFeatureMatchNode.h"
#include "OpencvDefectNode.h"
#include "AnomalyDetectNode.h"
#include "OpencvCaliperNode.h"
#include "OpencvTrainClassifierNode.h"
#include "OpencvClassifyNode.h"
#include "DnnInferNode.h"
#include "DeepOcrNode.h"
#include "OpencvTrackNode.h"
#include "OpencvCalibNode.h"
#include "OpencvUndistortNode.h"
#include "OpencvQrNode.h"
#include "ZxingBarcodeNode.h"
#include "TesseractOcrNode.h"
#include "FeatureSearchNode.h"
#include "ObjectCountingNode.h"
#include "ChannelSplitNode.h"
#include "ChannelMergeNode.h"

// 简洁注册宏：id=调色板ID，ch/en=中英文名，cat=分类，grp=工具库分组，T=工厂类
#define VFP_REG(T, id, ch, en, cat, grp) \
    r.registerNode({ QStringLiteral(id), QStringLiteral(ch), QStringLiteral(en), \
                     cat, QStringLiteral(grp), [](QObject *p) -> NodeBase * { return new T(p); }, QString() })

void registerAllNodes()
{
    auto &r = NodeRegistry::instance();

    // ===== 图像采集 =====
    // P10：ImageReadNode 已摘除，本地读图由 MVS 图像源的 LOCAL_FILE 模式承担
    VFP_REG(MvsImageSourceNode,   "MvsImageSourceNode",   "MVS\u56FE\u50CF\u6E90", "MVS Source",
            NodeBase::IMAGE_ACQUISITION, "\u56FE\u50CF\u91C7\u96C6");
    VFP_REG(OutputImageNode,      "OutputImageNode",      "\u8F93\u51FA\u56FE\u50CF", "Output Image",
            NodeBase::IMAGE_ACQUISITION, "\u56FE\u50CF\u91C7\u96C6");
    // HalconImageSourceNode 已移除注册（2026-11-08）：本平台采集统一走海康 MVS
    //（MvsImageSourceNode），HALCON 采集插件（hAcq*）已不在打包白名单里，
    // 注册这条只会让用户选到一个跑不起来的空入口。代码保留，需要时恢复本行即可。
    // VFP_REG(HalconImageSourceNode,"HalconImageSourceNode","Halcon\u56FE\u50CF\u6E90", "Halcon Source",
    //         NodeBase::IMAGE_ACQUISITION, "\u56FE\u50CF\u91C7\u96C6");

    // ===== 图像处理 =====
    VFP_REG(ColorConversionNode,  "ColorConversionNode",  "\u989C\u8272\u8F6C\u6362", "Color Conversion",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    // ThresholdNode 已移除注册：替换版环境区域算子有跨进程反转实证（另一进程阈值面积 31.5 错误）
    // VFP_REG(ThresholdNode,        "ThresholdNode",        "\u9608\u503C", "Threshold",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    // 替代：OpencvThresholdNode（固定阈值/OTSU 模式）
    VFP_REG(BlurNode,             "BlurNode",             "\u6A21\u7CCA", "Blur",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");

    // ===== 图像处理：形态学 =====
    // 形态学 6 节点已移除注册：区域算子跨进程反转风险（替代：OpencvMorphNode）
    // VFP_REG(DilateNode,           "DilateNode",           "\u81A8\u80C0", "Dilate",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    // VFP_REG(ErodeNode,            "ErodeNode",            "\u8150\u8680", "Erode",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    // VFP_REG(OpenNode,             "OpenNode",             "\u5F00\u8FD0\u7B97", "Open",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    // VFP_REG(CloseNode,            "CloseNode",            "\u95ED\u8FD0\u7B97", "Close",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    // VFP_REG(TopHatNode,           "TopHatNode",           "\u9876\u5E3D\u53D8\u6362", "Top Hat",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    // VFP_REG(BottomHatNode,        "BottomHatNode",        "\u5E95\u5E3D\u53D8\u6362", "Bottom Hat",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");

    // ===== 图像处理：仿射变换 =====
    // RotateImageNode 已移除注册：替换版环境 RotateImage 数值级验证垃圾输出（替代：OpencvRotateNode）
    // VFP_REG(RotateImageNode,      "RotateImageNode",      "\u56FE\u50CF\u65CB\u8F6C", "Rotate Image",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(TranslateImageNode,   "TranslateImageNode",   "\u56FE\u50CF\u5E73\u79FB", "Translate Image",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(ResizeNode,           "ResizeNode",           "\u56FE\u50CF\u7F29\u653E", "Resize",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(MirrorNode,           "MirrorNode",           "\u56FE\u50CF\u955C\u50CF", "Mirror",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");

    // ===== 图像处理：增强 =====
    VFP_REG(HistogramEqualizeNode,"HistogramEqualizeNode","\u76F4\u65B9\u56FE\u5747\u8861", "Histogram Equalize",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(ContrastStretchNode,  "ContrastStretchNode",  "\u5BF9\u6BD4\u5EA6\u62C9\u4F38", "Contrast Stretch",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(SharpenNode,          "SharpenNode",          "\u56FE\u50CF\u9510\u5316", "Sharpen",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(GrayStretchNode,      "GrayStretchNode",      "\u7070\u5EA6\u62C9\u4F38", "Gray Stretch",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(MedianFilterNode,     "MedianFilterNode",     "\u4E2D\u503C\u6EE4\u6CE2", "Median Filter",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");

    // ===== 图像处理：运算 =====
    // ImageAddNode/ImageMulNode 已移除注册：AddImage/MultImage 数值级验证错误（替代：Opencv图像运算）
    // VFP_REG(ImageAddNode,         "ImageAddNode",         "\u56FE\u50CF\u52A0\u6CD5", "Add Image",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    // VFP_REG(ImageMulNode,         "ImageMulNode",         "\u56FE\u50CF\u4E58\u6CD5", "Multiply Image",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    // ImageSub/Div 已改为 OpenCV subtract/divide（避免常数路径走 AddImage）
    VFP_REG(ImageSubNode,         "ImageSubNode",         "\u56FE\u50CF\u51CF\u6CD5", "Sub Image",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(ImageDivNode,         "ImageDivNode",         "\u56FE\u50CF\u9664\u6CD5", "Divide Image",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(ImageInvertNode,      "ImageInvertNode",      "\u56FE\u50CF\u6C42\u53CD", "Invert Image",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");

    // ===== 图像处理：通道分割/合并（SplitCombination）=====
    // 对标 VM 4.4 SplitCombination 类目；本仓此前为空，用 OpenCV + HALCON AccessChannel 组合实现
    VFP_REG(ChannelSplitNode,     "ChannelSplitNode",     "\u901A\u9053\u5206\u5272", "Channel Split",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(ChannelMergeNode,     "ChannelMergeNode",     "\u901A\u9053\u5408\u5E76", "Channel Merge",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");

    // ===== 图像处理：二值化/裁剪/转换 =====
    // OtsuThresholdNode 已移除注册：区域算子跨进程反转风险（替代：OpencvThresholdNode OTSU 模式）
    // VFP_REG(OtsuThresholdNode,    "OtsuThresholdNode",    "Otsu\u4E8C\u503C\u5316", "Otsu Threshold",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");

    // ===== 图像算法（OpenCV；旧方案名「OpenCV*」见下方 aliases）=====
    VFP_REG(OpencvThresholdNode,  "OpencvThresholdNode",  "二值化", "Threshold",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(OpencvAdaptiveThresholdNode, "OpencvAdaptiveThresholdNode",
            "自适应阈值", "Adaptive Threshold",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(OpencvCropNode,       "OpencvCropNode",       "ROI裁剪", "ROI Crop",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(OpencvImageArithNode, "OpencvImageArithNode", "图像运算", "Image Arith",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(OpencvRotateNode,     "OpencvRotateNode",     "图像旋转", "Rotate",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(OpencvPixelStatsNode, "OpencvPixelStatsNode", "灰度统计", "Pixel Stats",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(OpencvBlobNode,       "OpencvBlobNode",       "Blob分析", "Blob",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(OpencvMorphNode,      "OpencvMorphNode",      "形态学", "Morphology",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(OpencvEdgeNode,       "OpencvEdgeNode",       "边缘检测", "Edge",
            NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    VFP_REG(OpencvFitLineNode,    "OpencvFitLineNode",    "直线拟合", "Fit Line",
            NodeBase::SHAPE_ANALYSIS, "\u51E0\u4F55\u6D4B\u91CF");
    VFP_REG(OpencvFitCircleNode,  "OpencvFitCircleNode",  "圆拟合", "Fit Circle",
            NodeBase::SHAPE_ANALYSIS, "\u51E0\u4F55\u6D4B\u91CF");
    VFP_REG(OpencvTemplateMatchNode,"OpencvTemplateMatchNode", "高精度匹配", "High Precision Match",
            NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    VFP_REG(OpencvFeatureMatchNode, "OpencvFeatureMatchNode", "特征匹配", "Feature Match",
            NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    VFP_REG(FeatureSearchNode,  "FeatureSearchNode",  "特征检索", "Feature Search",
            NodeBase::SHAPE_ANALYSIS, "特征定位");
    VFP_REG(ObjectCountingNode, "ObjectCountingNode", "流水线计数", "Object Counting",
            NodeBase::MEASUREMENT, "特征定位");
    VFP_REG(OpencvDefectNode,     "OpencvDefectNode",     "缺陷检测", "Defect",
            NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    VFP_REG(AnomalyDetectNode,    "AnomalyDetectNode",    "异常检测", "Anomaly Detect",
            NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    VFP_REG(OpencvCaliperNode,    "OpencvCaliperNode",    "卡尺测量", "Caliper",
            NodeBase::SHAPE_ANALYSIS, "\u51E0\u4F55\u6D4B\u91CF");
    // 🥇 角度测量：替代替换版环境下被禁用的 HALCON AngleMeasureNode（纯几何，无 HALCON 区域链路）
    VFP_REG(OpencvAngleNode,      "OpencvAngleNode",      "角度测量", "Angle Measure",
            NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    VFP_REG(OpencvTrainClassifierNode, "OpencvTrainClassifierNode", "分类器训练", "Classifier Train",
            NodeBase::IMAGE_PROCESSING, "\u6DF1\u5EA6\u5B66\u4E60");
    VFP_REG(OpencvClassifyNode,       "OpencvClassifyNode",       "分类推理", "Classify Inference",
            NodeBase::IMAGE_PROCESSING, "\u6DF1\u5EA6\u5B66\u4E60");
    VFP_REG(DnnInferNode,             "DnnInferNode",             "ONNX深度学习推理", "ONNX DNN Inference",
            NodeBase::IMAGE_PROCESSING, "\u6DF1\u5EA6\u5B66\u4E60");
    // 🥈 目标检测：替代替换版环境下被禁用的 HALCON 区域检测（FR13.3 / G-P0-1）
    VFP_REG(DnnDetectNode,            "DnnDetectNode",            "ONNX目标检测", "ONNX DNN Detect",
            NodeBase::IMAGE_PROCESSING, "\u6DF1\u5EA6\u5B66\u4E60");
    // 🥇 分割：像素级缺陷区域输出（FR13.4 / G-P0-2），检测节点的下一环
    VFP_REG(DnnSegmentNode,           "DnnSegmentNode",           "ONNX分割", "ONNX DNN Segment",
            NodeBase::IMAGE_PROCESSING, "\u6DF1\u5EA6\u5B66\u4E60");
    // 🥉 相机 IO 控制：对标 VM 4.4 IO 控制（FR16.12），收敛为"仅相机 IO"
    // （经 GlobalCameraManager 走海康 MVS GenICam LineSelector/LineMode/LineStatus）
    VFP_REG(CameraIoNode,             "CameraIoNode",             "相机IO控制", "Camera IO Control",
            NodeBase::OUTPUT, "\u76F8\u673A IO");
    VFP_REG(OpencvCalibNode,      "OpencvCalibNode",      "相机标定", "Camera Calibration",
            NodeBase::SHAPE_ANALYSIS, "\u6807\u5B9A");
    // ③ 畸变校正 = ② 写侧（单例键 cam_params 的 9 元内参）的读侧；见推进计划 §3.2 结论 A
    VFP_REG(OpencvUndistortNode,  "OpencvUndistortNode",  "畸变校正", "Lens Undistort",
            NodeBase::IMAGE_PROCESSING, "\u6807\u5B9A");
    VFP_REG(OpencvQrNode,         "OpencvQrNode",         "二维码解码", "QR Decode",
            NodeBase::SHAPE_ANALYSIS, "\u8BC6\u522B");
    VFP_REG(ZxingBarcodeNode,     "ZxingBarcodeNode",     "ZXing条码解码", "ZXing Barcode",
            NodeBase::SHAPE_ANALYSIS, "\u8BC6\u522B");
    VFP_REG(TesseractOcrNode,     "TesseractOcrNode",     "TesseractOCR", "Tesseract OCR",
            NodeBase::SHAPE_ANALYSIS, "\u8BC6\u522B");
    VFP_REG(DeepOcrNode,          "DeepOcrNode",          "HALCON DeepOCR", "HALCON Deep OCR",
            NodeBase::SHAPE_ANALYSIS, "\u8BC6\u522B");
    VFP_REG(OpencvTrackNode,      "OpencvTrackNode",      "目标跟踪", "Object Track",
            NodeBase::IMAGE_PROCESSING, "\u8DDF\u8E2A");
    // DynThresholdNode 已移除注册：区域算子跨进程反转风险（替代：OpencvAdaptiveThresholdNode）
    // VFP_REG(DynThresholdNode,     "DynThresholdNode",     "\u52A8\u6001\u9608\u503C", "Dynamic Threshold",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    // CropNode 已移除注册：区域算子跨进程反转风险（替代：OpencvCropNode）
    // VFP_REG(CropNode,             "CropNode",             "ROI\u88C1\u526A", "ROI Crop",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    VFP_REG(ConvertImageNode,     "ConvertImageNode",     "\u7C7B\u578B\u8F6C\u6362", "Convert Type",
            NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");
    // PixelStatsNode 已移除注册：MinMaxGray 数值级验证垃圾输出（替代：Opencv灰度统计）
    // VFP_REG(PixelStatsNode,       "PixelStatsNode",       "\u7070\u5EA6\u7EDF\u8BA1", "Pixel Stats",
    //         NodeBase::IMAGE_PROCESSING, "\u56FE\u50CF\u5904\u7406");

    // ===== 特征定位 =====
    // BlobAnalysisNode 已移除注册：替换版环境区域几何特征数据错误（SmallestRectangle2 宽=0.78 实测）
    // VFP_REG(BlobAnalysisNode,     "BlobAnalysisNode",     "Blob\u5206\u6790", "Blob Analysis",
    //         NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    // 替代：OpencvBlobNode
    // EdgeDetectionNode 已移除注册：SobelAmp 数值级验证垃圾输出（替代：OpencvEdgeNode）
    // VFP_REG(EdgeDetectionNode,    "EdgeDetectionNode",    "\u8FB9\u7F18\u68C0\u6D4B", "Edge Detection",
    //         NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    // TemplateMatchNode 已移除注册：替换版环境 CreateShapeModel #1402 实测异常
    // VFP_REG(TemplateMatchNode,    "TemplateMatchNode",    "\u6A21\u677F\u5339\u914D", "Template Match",
    //         NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    // 替代：OpencvTemplateMatchNode
    // CalibrationNode 已移除注册：替换版环境 FindCalibObject #8403（描述文件损坏）实测异常
    // VFP_REG(CalibrationNode,      "CalibrationNode",      "\u76F8\u673A\u6807\u5B9A", "Calibration",
    //         NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    // 替代：OpencvCalibNode（需 OpenCV 4.8+）
    // OCR/条码识别节点已移除注册（替换版环境下 OCR 抛 #2404、条码区域损坏，
    // 均无 OpenCV 替代；代码保留在 src/，正常 HALCON 环境可恢复注册）
    // VFP_REG(OcrNode,          "OcrNode",          "OCR\u8BC6\u522B", "OCR",
    //         NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    // VFP_REG(BarcodeNode,      "BarcodeNode",      "\u6761\u7801\u8BC6\u522B", "Barcode",
    //         NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");

    // ===== 特征定位：Phase2 扩展 =====
    VFP_REG(CornerNode,           "CornerNode",           "\u89D2\u70B9\u68C0\u6D4B", "Corner Detect",
            NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    // EdgePointsNode 已移除注册：替换版环境 ThresholdSubPix 实测 Index out of range
    // VFP_REG(EdgePointsNode,       "EdgePointsNode",       "\u4E9A\u50CF\u7D20\u8FB9\u7F18\u70B9", "Edge Points",
    //         NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    // 替代：OpencvEdgeNode

    // ===== 几何测量：Phase2 扩展 =====
    // 测量类四节点已移除注册：替换版环境 Metrology 实测 Index out of range
    // 替代：OpencvCaliperNode / OpencvFitLineNode / OpencvFitCircleNode
    // VFP_REG(CaliperMeasureNode,   "CaliperMeasureNode",   "\u5361\u5C3A\u6D4B\u91CF", "Caliper",
    //         NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    // VFP_REG(FindLineNode,         "FindLineNode",         "\u7EBF\u6BB5\u67E5\u627E", "Find Line",
    //         NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    // VFP_REG(FindCircleNode,       "FindCircleNode",       "\u5706\u67E5\u627E", "Find Circle",
    //         NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    // VFP_REG(AngleMeasureNode,     "AngleMeasureNode",     "\u89D2\u5EA6\u6D4B\u91CF", "Angle Measure",
    //         NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    VFP_REG(PointLineDistanceNode,"PointLineDistanceNode","\u70B9\u7EBF\u8DDD\u79BB", "Point-Line Distance",
            NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    VFP_REG(PointCircleDistanceNode, "PointCircleDistanceNode", "\u70B9\u5706\u8DDD\u79BB", "Point-Circle Distance",
            NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    VFP_REG(DistanceMeasureNode,  "DistanceMeasureNode",  "\u4E24\u70B9\u8DDD\u79BB", "Distance PP",
            NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    VFP_REG(LineLineMeasureNode,  "LineLineMeasureNode",  "\u7EBF\u7EBF\u6D4B\u91CF", "Line-Line Measure",
            NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    VFP_REG(LineCircleMeasureNode,"LineCircleMeasureNode","\u7EBF\u5706\u6D4B\u91CF", "Line-Circle Measure",
            NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    VFP_REG(CircleCircleMeasureNode,"CircleCircleMeasureNode","\u5706\u5706\u6D4B\u91CF", "Circle-Circle Measure",
            NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    VFP_REG(PositionCorrectNode,  "PositionCorrectNode",  "\u4F4D\u7F6E\u4FEE\u6B63", "Position Correct",
            NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    VFP_REG(CoordinateTransformNode, "CoordinateTransformNode", "\u5750\u6807\u7CFB\u53D8\u6362", "Coordinate Transform",
            NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");

    // ===== 识别与标定：Phase3 =====
    // 二维码识别节点已移除注册（替换版下区域损坏不可靠，已由 OpenCV二维码解码节点替代）
    // VFP_REG(DataCode2DNode,   "DataCode2DNode",   "\u4E8C\u7EF4\u7801\u8BC6\u522B", "2D Code",
    //         NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    VFP_REG(NPointCalibNode,      "NPointCalibNode",      "N\u70B9\u6807\u5B9A", "N-Point Calib",
            NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    // CalibrationBoardNode 已移除注册：替换版环境 FindCalibObject #8403（描述文件损坏）实测异常
    // VFP_REG(CalibrationBoardNode, "CalibrationBoardNode", "\u6807\u5B9A\u677F\u6807\u5B9A", "Calib Board",
    //         NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");
    // 替代：OpencvCalibNode（需 OpenCV 4.8+）
    VFP_REG(HandEyeCalibNode,     "HandEyeCalibNode",     "\u624B\u773C\u6807\u5B9A", "Hand-Eye Calib",
            NodeBase::SHAPE_ANALYSIS, "\u7279\u5F81\u5B9A\u4F4D");

    // ===== 几何测量 =====
    VFP_REG(DistanceNode,         "DistanceNode",         "\u8DDD\u79BB", "Distance",
            NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    // AreaNode 已移除注册：区域算子跨进程反转风险（替代：OpencvBlobNode 输出面积端口）
    // VFP_REG(AreaNode,             "AreaNode",             "\u9762\u79EF", "Area",
    //         NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    // FitLineNode/FitCircleNode 已移除注册：内部依赖区域算子（Threshold+SelectShape），区域跨进程反转风险（替代：OpencvFitLineNode/OpencvFitCircleNode）
    // VFP_REG(FitLineNode,          "FitLineNode",          "\u76F4\u7EBF\u62DF\u5408", "Fit Line",
    //         NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");
    // VFP_REG(FitCircleNode,        "FitCircleNode",        "\u5706\u62DF\u5408", "Fit Circle",
    //         NodeBase::MEASUREMENT, "\u51E0\u4F55\u6D4B\u91CF");

    // ===== 逻辑与控制 =====
    VFP_REG(ConditionalNode,      "ConditionNode",        "\u6761\u4EF6\u5224\u65AD", "If-Else",
            NodeBase::LOGIC, "\u903B\u8F91\u4E0E\u63A7\u5236");
    VFP_REG(LoopNode,             "LoopNode",             "\u5FAA\u73AF", "Loop",
            NodeBase::LOGIC, "\u903B\u8F91\u4E0E\u63A7\u5236");

    // ===== 结果输出 =====
    VFP_REG(DisplaySinkNode,      "DisplayNode",          "\u663E\u793A", "Display",
            NodeBase::OUTPUT, "\u7ED3\u679C\u8F93\u51FA");
    VFP_REG(WriteFileNode,        "WriteFileNode",        "\u5199\u5165\u6587\u4EF6", "Write File",
            NodeBase::OUTPUT, "\u7ED3\u679C\u8F93\u51FA");
    VFP_REG(ScriptNode,           "ScriptNode",           "\u811A\u672C\u6267\u884C", "Script",
            NodeBase::OUTPUT, "\u7ED3\u679C\u8F93\u51FA");
    VFP_REG(ReceiveDataNode,      "ReceiveDataNode",      "\u63A5\u6536\u6570\u636E", "Receive Data",
            NodeBase::OUTPUT, "\u7ED3\u679C\u8F93\u51FA");
    VFP_REG(SendDataNode,         "SendDataNode",         "\u53D1\u9001\u6570\u636E", "Send Data",
            NodeBase::OUTPUT, "\u7ED3\u679C\u8F93\u51FA");
    VFP_REG(ProtocolParseNode,    "ProtocolParseNode",    "\u534F\u8BAE\u89E3\u6790", "Protocol Parse",
            NodeBase::OUTPUT, "\u7ED3\u679C\u8F93\u51FA");
    VFP_REG(FormatNode,           "FormatNode",           "\u683C\u5F0F\u5316", "Format",
            NodeBase::OUTPUT, "\u7ED3\u679C\u8F93\u51FA");

    // ===== 逻辑与数据：Phase5 =====
    VFP_REG(FormulaNode,          "FormulaNode",          "\u516C\u5F0F\u8BA1\u7B97", "Formula",
            NodeBase::LOGIC, "\u903B\u8F91\u4E0E\u63A7\u5236");
    VFP_REG(DelayNode,            "DelayNode",            "\u5EF6\u65F6", "Delay",
            NodeBase::LOGIC, "\u903B\u8F91\u4E0E\u63A7\u5236");
    // FR15.10 运行期子流程：调用点算子（引用方案内命名子图，执行器内联调度）
    VFP_REG(SubFlowNode,          "SubFlowNode",          "\u5B50\u6D41\u7A0B", "SubFlow",
            NodeBase::LOGIC, "\u903B\u8F91\u4E0E\u63A7\u5236");
    VFP_REG(CounterNode,          "CounterNode",          "\u6761\u4EF6\u8BA1\u6570", "Counter",
            NodeBase::LOGIC, "\u903B\u8F91\u4E0E\u63A7\u5236");
    VFP_REG(FilterNode,           "FilterNode",           "\u6570\u636E\u7B5B\u9009", "Filter",
            NodeBase::LOGIC, "\u903B\u8F91\u4E0E\u63A7\u5236");
    VFP_REG(ClassifyNode,         "ClassifyNode",         "\u6570\u636E\u5206\u7C7B", "Classify",
            NodeBase::LOGIC, "\u903B\u8F91\u4E0E\u63A7\u5236");
    VFP_REG(SortNode,             "SortNode",             "\u6570\u636E\u6392\u5E8F", "Sort",
            NodeBase::LOGIC, "\u903B\u8F91\u4E0E\u63A7\u5236");
    VFP_REG(RecordNode,           "RecordNode",           "\u6570\u636E\u8BB0\u5F55", "Record",
            NodeBase::OUTPUT, "\u7ED3\u679C\u8F93\u51FA");

    // ---- 算子简介（模块箱悬停提示 / 模块窗帮助共用同一份口径）----
    // 每个注册节点一条，说明“这个算子做什么、需要什么关键资源”，不写实现细节。
    r.setDescription(QStringLiteral("MvsImageSourceNode"),
                     QStringLiteral("图像源：海康 MVS 相机取图，或读取本地图像文件/文件夹（支持多图轮换）"));
    r.setDescription(QStringLiteral("OutputImageNode"),
                     QStringLiteral("把输入图像按命名规则保存到硬盘（支持大文件存图策略）"));
    r.setDescription(QStringLiteral("HalconImageSourceNode"),
                     QStringLiteral("HALCON 采集接口取图（需 HALCON 采集设备）"));

    r.setDescription(QStringLiteral("ColorConversionNode"),
                     QStringLiteral("在 BGR/灰度/HSV 等色彩空间之间转换"));
    r.setDescription(QStringLiteral("BlurNode"),
                     QStringLiteral("均值/高斯模糊，用于降噪与平滑"));
    r.setDescription(QStringLiteral("TranslateImageNode"),
                     QStringLiteral("按像素偏移平移图像（可设边界填充）"));
    r.setDescription(QStringLiteral("ResizeNode"),
                     QStringLiteral("按比例或目标尺寸缩放图像"));
    r.setDescription(QStringLiteral("MirrorNode"),
                     QStringLiteral("水平/垂直镜像翻转图像"));
    r.setDescription(QStringLiteral("HistogramEqualizeNode"),
                     QStringLiteral("直方图均衡，提升全局对比度"));
    r.setDescription(QStringLiteral("ContrastStretchNode"),
                     QStringLiteral("对比度线性拉伸，拉开灰度动态范围"));
    r.setDescription(QStringLiteral("SharpenNode"),
                     QStringLiteral("锐化滤波，增强边缘细节"));
    r.setDescription(QStringLiteral("GrayStretchNode"),
                     QStringLiteral("灰度拉伸/归一化到指定区间"));
    r.setDescription(QStringLiteral("MedianFilterNode"),
                     QStringLiteral("中值滤波，去除椒盐噪声"));
    r.setDescription(QStringLiteral("ImageSubNode"),
                     QStringLiteral("两幅图像逐像素相减（取绝对差）"));
    r.setDescription(QStringLiteral("ImageDivNode"),
                     QStringLiteral("两幅图像逐像素相除"));
    r.setDescription(QStringLiteral("ImageInvertNode"),
                     QStringLiteral("灰度求反（255 - 像素值）"));
    r.setDescription(QStringLiteral("OpencvThresholdNode"),
                     QStringLiteral("固定阈值/OTSU 二值化"));
    r.setDescription(QStringLiteral("OpencvAdaptiveThresholdNode"),
                     QStringLiteral("自适应局部阈值二值化"));
    r.setDescription(QStringLiteral("OpencvCropNode"),
                     QStringLiteral("按 ROI 矩形裁剪图像"));
    r.setDescription(QStringLiteral("OpencvImageArithNode"),
                     QStringLiteral("图像与常数/图像的加、减、乘、除"));
    r.setDescription(QStringLiteral("OpencvRotateNode"),
                     QStringLiteral("任意角度旋转图像（可扩边/裁剪）"));
    r.setDescription(QStringLiteral("OpencvPixelStatsNode"),
                     QStringLiteral("统计 ROI 内灰度均值/方差/极值"));
    r.setDescription(QStringLiteral("OpencvBlobNode"),
                     QStringLiteral("连通域 Blob 分析（面积/重心/外接框）"));
    r.setDescription(QStringLiteral("OpencvMorphNode"),
                     QStringLiteral("腐蚀/膨胀/开/闭等形态学运算"));
    r.setDescription(QStringLiteral("ConvertImageNode"),
                     QStringLiteral("图像数据类型/通道数转换"));
    r.setDescription(QStringLiteral("ChannelSplitNode"),
                     QStringLiteral("多通道图像拆成独立单通道（RGB 或 HSV，按 colorSpace 参数）"));
    r.setDescription(QStringLiteral("ChannelMergeNode"),
                     QStringLiteral("2～4 个单通道灰度合并成多通道图像"));

    r.setDescription(QStringLiteral("OpencvEdgeNode"),
                     QStringLiteral("Canny/Sobel 边缘检测"));
    r.setDescription(QStringLiteral("OpencvFitLineNode"),
                     QStringLiteral("由点集拟合直线（最小二乘）"));
    r.setDescription(QStringLiteral("OpencvFitCircleNode"),
                     QStringLiteral("由点集拟合圆（圆心/半径）"));
    r.setDescription(QStringLiteral("OpencvTemplateMatchNode"),
                     QStringLiteral("高精度模板匹配（GOC 边缘梯度，默认；可切灰度匹配）"));
    r.setDescription(QStringLiteral("OpencvFeatureMatchNode"),
                     QStringLiteral("ORB/SIFT 特征点匹配与目标定位"));
    r.setDescription(QStringLiteral("FeatureSearchNode"),
                     QStringLiteral("图库特征检索：入库或按图查图（TopK）"));
    r.setDescription(QStringLiteral("ObjectCountingNode"),
                     QStringLiteral("YOLO 检测 + 跨帧跟踪 + 过线计数"));
    r.setDescription(QStringLiteral("OpencvDefectNode"),
                     QStringLiteral("黄金模板差影 + 形态学残差判缺陷"));
    r.setDescription(QStringLiteral("AnomalyDetectNode"),
                     QStringLiteral("无监督异常检测（需先建立基线模型）"));
    r.setDescription(QStringLiteral("OpencvCaliperNode"),
                     QStringLiteral("卡尺沿搜索线找边缘并测量间距"));
    r.setDescription(QStringLiteral("OpencvAngleNode"),
                     QStringLiteral("三点/两线夹角测量"));
    r.setDescription(QStringLiteral("PointLineDistanceNode"),
                     QStringLiteral("点到直线距离"));
    r.setDescription(QStringLiteral("PointCircleDistanceNode"),
                     QStringLiteral("点到圆心距离（可含半径修正）"));
    r.setDescription(QStringLiteral("DistanceMeasureNode"),
                     QStringLiteral("两点欧氏距离"));
    r.setDescription(QStringLiteral("LineLineMeasureNode"),
                     QStringLiteral("两条直线的交点、夹角与绝对距离（订阅或坐标绘制）"));
    r.setDescription(QStringLiteral("LineCircleMeasureNode"),
                     QStringLiteral("直线与圆的交点、圆心垂足与圆心到直线距离"));
    r.setDescription(QStringLiteral("CircleCircleMeasureNode"),
                     QStringLiteral("两圆的交点、圆心距与位置关系（内含/内切/相交/外切/外离）"));
    r.setDescription(QStringLiteral("DistanceNode"),
                     QStringLiteral("两点距离测量（通用）"));
    r.setDescription(QStringLiteral("PositionCorrectNode"),
                     QStringLiteral("用仿射变换修正点位/坐标系"));
    r.setDescription(QStringLiteral("CoordinateTransformNode"),
                     QStringLiteral("齐次变换矩阵作用于点坐标"));
    r.setDescription(QStringLiteral("NPointCalibNode"),
                     QStringLiteral("N 点标定：像素坐标 → 世界坐标"));
    r.setDescription(QStringLiteral("HandEyeCalibNode"),
                     QStringLiteral("手眼标定：像素坐标 → 机器人坐标"));
    r.setDescription(QStringLiteral("OpencvCalibNode"),
                     QStringLiteral("棋盘格相机标定（内参与畸变系数）"));
    r.setDescription(QStringLiteral("OpencvUndistortNode"),
                     QStringLiteral("按相机内参做畸变校正"));
    r.setDescription(QStringLiteral("CornerNode"),
                     QStringLiteral("Harris/Shi-Tomasi 角点检测"));

    r.setDescription(QStringLiteral("OpencvTrainClassifierNode"),
                     QStringLiteral("训练分类模型（特征/深度）"));
    r.setDescription(QStringLiteral("OpencvClassifyNode"),
                     QStringLiteral("加载模型对图像分类"));
    r.setDescription(QStringLiteral("DnnInferNode"),
                     QStringLiteral("通用 ONNX 模型推理"));
    r.setDescription(QStringLiteral("DnnDetectNode"),
                     QStringLiteral("ONNX 目标检测（YOLO 系列）"));
    r.setDescription(QStringLiteral("DnnSegmentNode"),
                     QStringLiteral("ONNX 语义/实例分割"));
    r.setDescription(QStringLiteral("OpencvQrNode"),
                     QStringLiteral("OpenCV 二维码检测与解码"));
    r.setDescription(QStringLiteral("ZxingBarcodeNode"),
                     QStringLiteral("ZXing 一维码/二维码解码"));
    r.setDescription(QStringLiteral("TesseractOcrNode"),
                     QStringLiteral("Tesseract 文字识别（需语言数据）"));
    r.setDescription(QStringLiteral("DeepOcrNode"),
                     QStringLiteral("HALCON DeepOCR 文字识别（需 HALCON 模型）"));
    r.setDescription(QStringLiteral("OpencvTrackNode"),
                     QStringLiteral("帧间模板匹配目标跟踪"));
    r.setDescription(QStringLiteral("CameraIoNode"),
                     QStringLiteral("相机 IO/触发/频闪控制"));

    r.setDescription(QStringLiteral("ConditionNode"),
                     QStringLiteral("条件判断，输出 TRUE/FALSE 两路分支"));
    r.setDescription(QStringLiteral("LoopNode"),
                     QStringLiteral("循环体控制（按次数或条件）"));
    r.setDescription(QStringLiteral("DisplayNode"),
                     QStringLiteral("在运行界面显示图像/文本/结果"));
    r.setDescription(QStringLiteral("WriteFileNode"),
                     QStringLiteral("将结果写入文件（CSV/TXT/图像）"));
    r.setDescription(QStringLiteral("ScriptNode"),
                     QStringLiteral("调用外部脚本执行自定义逻辑"));
    r.setDescription(QStringLiteral("ReceiveDataNode"),
                     QStringLiteral("从通讯设备接收数据"));
    r.setDescription(QStringLiteral("SendDataNode"),
                     QStringLiteral("向通讯设备发送数据"));
    r.setDescription(QStringLiteral("ProtocolParseNode"),
                     QStringLiteral("解析通讯报文为结构化数据"));
    r.setDescription(QStringLiteral("FormatNode"),
                     QStringLiteral("按模板格式化字符串"));
    r.setDescription(QStringLiteral("FormulaNode"),
                     QStringLiteral("表达式求值（可引用上游端口数值）"));
    r.setDescription(QStringLiteral("DelayNode"),
                     QStringLiteral("延时/节拍控制"));
    r.setDescription(QStringLiteral("SubFlowNode"),
                     QStringLiteral("调用方案内命名子流程"));
    r.setDescription(QStringLiteral("CounterNode"),
                     QStringLiteral("条件为真时累计计数"));
    r.setDescription(QStringLiteral("FilterNode"),
                     QStringLiteral("按条件筛选数据"));
    r.setDescription(QStringLiteral("ClassifyNode"),
                     QStringLiteral("按阈值区间对数值分类"));
    r.setDescription(QStringLiteral("SortNode"),
                     QStringLiteral("对数据集合排序"));
    r.setDescription(QStringLiteral("RecordNode"),
                     QStringLiteral("将检测结果写入数据库"));

    r.addAliases(QStringLiteral("OpencvThresholdNode"),
                 {QStringLiteral("OpenCV二值化"), QStringLiteral("OpenCV Threshold")});
    r.addAliases(QStringLiteral("OpencvAdaptiveThresholdNode"),
                 {QStringLiteral("OpenCV自适应阈值"), QStringLiteral("OpenCV Adaptive Threshold")});
    r.addAliases(QStringLiteral("OpencvCropNode"),
                 {QStringLiteral("OpenCV ROI裁剪"), QStringLiteral("OpenCV ROI Crop")});
    r.addAliases(QStringLiteral("OpencvImageArithNode"),
                 {QStringLiteral("OpenCV图像运算"), QStringLiteral("OpenCV Image Arith")});
    r.addAliases(QStringLiteral("OpencvRotateNode"),
                 {QStringLiteral("OpenCV图像旋转"), QStringLiteral("OpenCV Rotate")});
    r.addAliases(QStringLiteral("OpencvPixelStatsNode"),
                 {QStringLiteral("OpenCV灰度统计"), QStringLiteral("OpenCV Pixel Stats")});
    r.addAliases(QStringLiteral("OpencvBlobNode"),
                 {QStringLiteral("OpenCV Blob分析"), QStringLiteral("OpenCV Blob")});
    r.addAliases(QStringLiteral("OpencvMorphNode"),
                 {QStringLiteral("OpenCV形态学"), QStringLiteral("OpenCV Morphology")});
    r.addAliases(QStringLiteral("OpencvEdgeNode"),
                 {QStringLiteral("OpenCV边缘检测"), QStringLiteral("OpenCV Edge")});
    r.addAliases(QStringLiteral("OpencvFitLineNode"),
                 {QStringLiteral("OpenCV直线拟合"), QStringLiteral("OpenCV Fit Line")});
    r.addAliases(QStringLiteral("OpencvFitCircleNode"),
                 {QStringLiteral("OpenCV圆拟合"), QStringLiteral("OpenCV Fit Circle")});
    r.addAliases(QStringLiteral("OpencvTemplateMatchNode"),
                 {QStringLiteral("模板匹配"), QStringLiteral("OpenCV模板匹配"),
                  QStringLiteral("OpenCV Template Match"), QStringLiteral("Template Match")});
    r.addAliases(QStringLiteral("OpencvFeatureMatchNode"),
                 {QStringLiteral("OpenCV特征匹配"), QStringLiteral("OpenCV Feature Match")});
    r.addAliases(QStringLiteral("OpencvDefectNode"),
                 {QStringLiteral("OpenCV缺陷检测"), QStringLiteral("OpenCV Defect")});
    r.addAliases(QStringLiteral("OpencvCaliperNode"),
                 {QStringLiteral("OpenCV卡尺测量"), QStringLiteral("OpenCV Caliper")});
    r.addAliases(QStringLiteral("OpencvAngleNode"),
                 {QStringLiteral("OpenCV角度测量"), QStringLiteral("OpenCV Angle Measure")});
    r.addAliases(QStringLiteral("LineLineMeasureNode"),
                 {QStringLiteral("线线夹角"), QStringLiteral("两线夹角"),
                  QStringLiteral("Line Line Measure"), QStringLiteral("LineIntersection")});
    r.addAliases(QStringLiteral("LineCircleMeasureNode"),
                 {QStringLiteral("线圆交点"), QStringLiteral("直线与圆"),
                  QStringLiteral("Line Circle Measure"), QStringLiteral("LineCircleIntersection")});
    r.addAliases(QStringLiteral("CircleCircleMeasureNode"),
                 {QStringLiteral("圆圆交点"), QStringLiteral("两圆位置关系"),
                  QStringLiteral("Circle Circle Measure"), QStringLiteral("CircleIntersection")});
    r.addAliases(QStringLiteral("DnnDetectNode"),
                 {QStringLiteral("OpenCV目标检测"), QStringLiteral("OpenCV YOLO"), QStringLiteral("ONNX检测")});
    r.addAliases(QStringLiteral("DnnSegmentNode"),
                 {QStringLiteral("OpenCV分割"), QStringLiteral("OpenCV YOLO-Seg"), QStringLiteral("ONNX分割"),
                  QStringLiteral("UNet"), QStringLiteral("语义分割"), QStringLiteral("实例分割")});
    r.addAliases(QStringLiteral("CameraIoNode"),
                 {QStringLiteral("相机IO"), QStringLiteral("相机数字IO"), QStringLiteral("Camera IO"),
                  QStringLiteral("相机触发输出"), QStringLiteral("相机频闪")});
    r.addAliases(QStringLiteral("OpencvTrainClassifierNode"),
                 {QStringLiteral("OpenCV分类器训练"), QStringLiteral("OpenCV Classifier Train")});
    r.addAliases(QStringLiteral("OpencvClassifyNode"),
                 {QStringLiteral("OpenCV分类推理"), QStringLiteral("OpenCV Classify")});
    r.addAliases(QStringLiteral("OpencvCalibNode"),
                 {QStringLiteral("OpenCV相机标定"), QStringLiteral("OpenCV Camera Calibration")});
    r.addAliases(QStringLiteral("OpencvQrNode"),
                 {QStringLiteral("OpenCV二维码解码"), QStringLiteral("OpenCV QR Decode")});
    r.addAliases(QStringLiteral("OpencvTrackNode"),
                 {QStringLiteral("OpenCV目标跟踪"), QStringLiteral("OpenCV Object Track")});
    r.addAliases(QStringLiteral("ChannelSplitNode"),
                 {QStringLiteral("通道拆分"), QStringLiteral("分通道"),
                  QStringLiteral("Channel Split"), QStringLiteral("Split Channel")});
    r.addAliases(QStringLiteral("ChannelMergeNode"),
                 {QStringLiteral("通道组合"), QStringLiteral("合成通道"),
                  QStringLiteral("Channel Merge"), QStringLiteral("Compose Channel")});
}

#undef VFP_REG

NodeRegistry &NodeRegistry::instance()
{
    static NodeRegistry s_instance;
    return s_instance;
}

NodeRegistry::NodeRegistry()
{
}

void NodeRegistry::registerNode(const NodeRegistration &reg)
{
    // 同名/同 ID 覆盖（允许后续阶段替换实现）
    for (int i = 0; i < m_regs.size(); ++i) {
        if (m_regs[i].id == reg.id) {
            m_regs[i] = reg;
            return;
        }
    }
    m_regs.append(reg);
}

void NodeRegistry::addAliases(const QString &id, const QStringList &aliases)
{
    for (auto &reg : m_regs) {
        if (reg.id == id) {
            reg.aliases = aliases;
            return;
        }
    }
}

void NodeRegistry::setDescription(const QString &id, const QString &description)
{
    for (auto &reg : m_regs) {
        if (reg.id == id) {
            reg.description = description;
            return;
        }
    }
}

NodeBase *NodeRegistry::createById(const QString &id, QObject *parent) const
{
    const NodeRegistration *reg = findById(id);
    if (!reg) return nullptr;
    if (!reg->factory) return nullptr;
    NodeBase *node = reg->factory(parent);
    if (node && node->name().isEmpty())
        node->setName(reg->displayName);
    if (node)
        node->setProperty("vfpNodeTypeId", reg->id); // 复制算子时用于识别具体类型
    return node;
}

NodeBase *NodeRegistry::createByName(const QString &name, QObject *parent) const
{
    const NodeRegistration *reg = findByName(name);
    if (!reg) return nullptr;
    if (!reg->factory) return nullptr;
    NodeBase *node = reg->factory(parent);
    if (node && node->name().isEmpty())
        node->setName(reg->displayName);
    if (node)
        node->setProperty("vfpNodeTypeId", reg->id); // 复制算子时用于识别具体类型
    return node;
}

const NodeRegistration *NodeRegistry::findById(const QString &id) const
{
    for (const auto &reg : m_regs) {
        if (reg.id == id)
            return &reg;
    }
    return nullptr;
}

const NodeRegistration *NodeRegistry::findByName(const QString &name) const
{
    const QString trimmed = name.trimmed();
    for (const auto &reg : m_regs) {
        if (reg.displayName == trimmed
            || reg.englishName.compare(trimmed, Qt::CaseInsensitive) == 0
            || reg.aliases.contains(trimmed, Qt::CaseInsensitive))
            return &reg;
    }
    return nullptr;
}

NodeDescriptor NodeRegistry::describeById(const QString &id) const
{
    const NodeRegistration *reg = findById(id);
    if (!reg || !reg->factory)
        return {};

    // init() 是生产初始化入口（可能建端口/资源）；临时节点用 QScopedPointer 管理，
    // 异常时也绝不泄漏，并保留失败可观测（返回空描述而非吞异常）。
    QScopedPointer<NodeBase> node(reg->factory(nullptr));
    if (!node)
        return {};

    node->setProperty("vfpNodeTypeId", reg->id);
    if (node->name().isEmpty())
        node->setName(reg->displayName);
    try {
        node->init();
        NodeDescriptor descriptor = node->descriptor();
        descriptor.id = reg->id;
        descriptor.displayName = reg->displayName;
        descriptor.category = static_cast<int>(reg->category);
        return descriptor;
    } catch (const std::exception &e) {
        VFP_DEBUG << "describeById: init/descriptor failed:" << reg->id << e.what();
    } catch (...) {
        VFP_DEBUG << "describeById: unknown init/descriptor failure:" << reg->id;
    }
    return {};
}

bool NodeRegistry::matchesSearchKeyword(const NodeRegistration &reg, const QString &keyword)
{
    const QString q = keyword.trimmed();
    if (q.isEmpty()) return false;       // 「空即全显」留在调用点，不混进口径里
    if (reg.displayName.contains(q, Qt::CaseInsensitive)) return true;
    if (reg.englishName.contains(q, Qt::CaseInsensitive)) return true;
    for (const QString &alias : reg.aliases) {
        if (alias.contains(q, Qt::CaseInsensitive)) return true;
    }
    return false;
}

QStringList NodeRegistry::groups() const
{
    QStringList groups;
    for (const auto &reg : m_regs) {
        if (!groups.contains(reg.group))
            groups.append(reg.group);
    }
    return groups;
}

QList<const NodeRegistration *> NodeRegistry::byGroup(const QString &group) const
{
    QList<const NodeRegistration *> result;
    for (const auto &reg : m_regs) {
        if (reg.group == group)
            result.append(&reg);
    }
    return result;
}
