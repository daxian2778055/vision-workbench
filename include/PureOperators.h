#pragma once

#include <QString>

#include <QVector>

#include <opencv2/core.hpp>
#include "ImageFrame.h"

/// OP-021：代表算子的纯执行层。签名只收值/OpenCV 矩阵，不收 NodeBase/QWidget/FlowScene。
/// 节点保留 ImageFrame/DataObject 适配、参数快照与结果/状态写回；这里只做数值与像素计算。
namespace vfp::operators {

struct ThresholdResult {
    cv::Mat binary;
    int foregroundPixels = 0;
    bool ok = false;
    QString error;
};

/// 硬阈值（binaryType==0）：低<高取区间内，低>高取区间外；allowed 为 ROI/掩膜合成结果。
ThresholdResult thresholdHard(const cv::Mat &gray, int low, int high,
                              const cv::Mat &allowed);

struct ClassifyParams {
    double low = 0.0;
    double high = 100.0;
    QString nameLow = QStringLiteral("低");
    QString nameMid = QStringLiteral("中");
    QString nameHigh = QStringLiteral("高");
};

struct ClassifyResult {
    QString category;          ///< 仅在 valid=true 时有意义；失败时为空，禁止伪造“中/OK”
    bool valid = false;        ///< 输入数值与分类参数是否有效（不是工件 OK/NG 判定）
    QString error;             ///< 失败原因，供节点写入 lastError
};

/// 缺值/非有限值必须显式传入 hasValue=false，不能把数值 0 当成缺值，
/// 也不能把无效输入归入 nameMid（现场可能恰好把“中”命名为 OK）。
ClassifyResult classify(bool hasValue, double value, const ClassifyParams &params);

/// Blob 最终保留集的纯统计视图：只带数值，不连通域标签或节点参数表。
struct BlobCandidateView {
    double area = 0.0;
    double cx = 0.0;
    double cy = 0.0;
    double w = 0.0;
    double h = 0.0;
};

struct BlobSummary {
    int count = 0;
    double totalArea = 0.0;
    double minArea = 0.0;
    double maxArea = 0.0;
    double meanArea = 0.0;
    double maxRow = 0.0;
    double maxCol = 0.0;
    double maxW = 0.0;
    double maxH = 0.0;
};

BlobSummary summarizeBlobs(const QVector<BlobCandidateView> &candidates);

struct LocalImageResult {
    ImageFrame image;
    bool ok = false;
    QString error;
};

/// 路径 → ImageFrame（OpenCV 解码、Unicode 路径安全、可选 mono8 转换）的纯读取边界。
LocalImageResult readLocalImage(const QString &path, bool mono8);

}   // namespace vfp::operators
