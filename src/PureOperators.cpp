#include "PureOperators.h"
#include "OpencvUtil.h"
#include "VmSharedText.h"

#include <algorithm>
#include <cmath>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <QFile>


namespace vfp::operators {

ThresholdResult thresholdHard(const cv::Mat &gray, int low, int high,
                              const cv::Mat &allowed)
{
    ThresholdResult result;
    if (gray.empty()) {
        result.error = QStringLiteral("纯二值化：输入图像为空");
        return result;
    }
    if (gray.depth() != CV_8U) {
        result.error = QStringLiteral("纯二值化：仅支持 8 位单通道图像");
        return result;
    }
    const int lo = std::min(low, high);
    const int hi = std::max(low, high);
    cv::Mat inRangeMask;
    cv::inRange(gray, cv::Scalar(lo), cv::Scalar(hi), inRangeMask);
    if (low > high)
        cv::bitwise_not(inRangeMask, inRangeMask);
    result.binary = inRangeMask;
    if (!allowed.empty()) {
        if (allowed.size() != gray.size() || allowed.type() != CV_8U) {
            result.error = QStringLiteral("纯二值化：ROI/掩膜尺寸或类型与输入图像不一致");
            return result;
        }
        cv::Mat masked;
        cv::bitwise_and(inRangeMask, allowed, masked);
        result.binary = masked;
    }
    result.foregroundPixels = static_cast<int>(cv::countNonZero(result.binary));
    result.ok = true;
    return result;
}

ClassifyResult classify(bool hasValue, double value, const ClassifyParams &params)
{
    ClassifyResult result;
    if (!hasValue) {
        result.error = QStringLiteral("数据分类：输入没有有效数值（上游缺值、测量结果无效或类型不可转换）");
        return result;
    }
    if (!std::isfinite(value)) {
        result.error = QStringLiteral("数据分类：输入数值不是有限数（NaN/Inf）");
        return result;
    }
    if (!std::isfinite(params.low) || !std::isfinite(params.high)) {
        result.error = QStringLiteral("数据分类：低/高阈值必须是有限数");
        return result;
    }
    if (params.nameLow.isEmpty() || params.nameMid.isEmpty() || params.nameHigh.isEmpty()) {
        result.error = QStringLiteral("数据分类：低/中/高分类名称不能为空");
        return result;
    }
    if (value < params.low) result.category = params.nameLow;
    else if (value > params.high) result.category = params.nameHigh;
    else result.category = params.nameMid;
    result.valid = true;
    return result;
}

BlobSummary summarizeBlobs(const QVector<BlobCandidateView> &candidates)
{
    BlobSummary summary;
    for (const auto &c : candidates) {
        summary.totalArea += c.area;
        if (c.area > summary.maxArea || summary.count == 0) {
            summary.maxArea = c.area;
            summary.maxRow = c.cy;
            summary.maxCol = c.cx;
            summary.maxW = c.w;
            summary.maxH = c.h;
        }
        if (c.area < summary.minArea || summary.count == 0)
            summary.minArea = c.area;
        ++summary.count;
    }
    if (summary.count > 0)
        summary.meanArea = summary.totalArea / summary.count;
    return summary;
}

LocalImageResult readLocalImage(const QString &path, bool mono8)
{
    LocalImageResult result;
    if (path.trimmed().isEmpty()) {
        result.error = QStringLiteral("图像读取失败：路径为空");
        return result;
    }
    // 使用 QFile + imdecode：Windows 下中文/Unicode 路径不会被 cv::imread 误判。
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        result.error = QStringLiteral("图像读取失败：无法打开文件 %1（%2）")
                           .arg(path, file.errorString());
        return result;
    }
    const QByteArray bytes = file.readAll();
    file.close();
    if (bytes.isEmpty()) {
        result.error = QStringLiteral("图像读取失败：文件为空 ") + path;
        return result;
    }
    try {
        const std::vector<uchar> buffer(bytes.constBegin(), bytes.constEnd());
        cv::Mat decoded = cv::imdecode(buffer, cv::IMREAD_UNCHANGED);
        if (decoded.empty()) {
            result.error = QStringLiteral("图像解码失败：") + path;
            return result;
        }
        if (mono8 && decoded.channels() > 1) {
            cv::Mat gray;
            if (decoded.channels() == 3)
                cv::cvtColor(decoded, gray, cv::COLOR_BGR2GRAY);
            else if (decoded.channels() == 4)
                cv::cvtColor(decoded, gray, cv::COLOR_BGRA2GRAY);
            if (!gray.empty())
                decoded = gray;
        }
        result.image = ImageFrame(decoded);
        if (!result.image.IsInitialized()) {
            result.error = QStringLiteral("图像读取失败：解码结果无效 ") + path;
            return result;
        }
        result.ok = true;
        return result;
    } catch (const std::exception &e) {
        result.error = QStringLiteral("图像读取异常：") + QString::fromUtf8(e.what());
        return result;
    } catch (...) {
        result.error = VmSharedText::imageReadUnknownError();
        return result;
    }
}

}   // namespace vfp::operators
