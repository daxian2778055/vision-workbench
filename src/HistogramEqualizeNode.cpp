#include "HistogramEqualizeNode.h"
#include "NodeResultFields.h"
#include "DataObject.h"
#include "OpencvUtil.h"
#include "AppLog.h"
#include <opencv2/imgproc.hpp>
#include <QWidget>
#include <QRectF>

HistogramEqualizeNode::HistogramEqualizeNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("直方图均衡"));
    m_type = IMAGE_PROCESSING;
}

void HistogramEqualizeNode::init()
{
    HalconNode::init();
    // 对齐 VM 4.4 图像归一化「直方图均衡化」类型：无运行参数。
}

void HistogramEqualizeNode::run(bool /*autoSwitch*/)
{
    // 直接 run()（测试/嵌入调用）不经过 process() 的每轮清场：先作废上一轮原因。
    invalidateRoundReasonFields();
    try {
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("直方图均衡：缺少输入图像");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        cv::Mat mat = OpencvUtil::imageToMatView(input);
        if (mat.empty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("直方图均衡：输入图像无法转换为 OpenCV 矩阵");
            m_params["moduleStatus"] = false;
            return;
        }
        // cv::equalizeHist 只接受 CV_8UC1；提前用统一口径给出可读建议，避免落入 OpenCV 断言文本。
        QString depthWhy;
        if (!OpencvUtil::requireGray8(mat, &depthWhy)) {
            m_params[QStringLiteral("lastError")] = depthWhy;
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        if (mat.channels() == 3)
            cv::cvtColor(mat, mat, cv::COLOR_BGR2GRAY);

        cv::Mat processed;
        cv::equalizeHist(mat, processed);

        // ROI + 掩膜：ROI 内均衡，ROI 外保留原图。
        cv::Rect roiRect;
        const RoiShape roi = geometryRoi();
        if (roi.type == RoiType::Rect) {
            const QRectF box = QRectF(roi.p1, roi.p2).normalized();
            if (box.width() > 1.0 && box.height() > 1.0)
                roiRect = cv::Rect(int(box.x()), int(box.y()), int(box.width()), int(box.height()));
        }
        QString roiWhy;
        if (!OpencvUtil::roiOverlapsImage(mat.size(), roiRect, &roiWhy)) {
            m_params[QStringLiteral("lastError")] = roiWhy;
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        cv::Mat allowed = OpencvUtil::allowedMask(mat.size(), roiRect, editMask());
        OpencvUtil::keepOriginalOutside(processed, mat, allowed);

        m_params["moduleStatus"] = true;
        m_outputImage = OpencvUtil::matToImage(processed);
    } catch (const std::exception &e) {
        VFP_DEBUG << "HistogramEqualizeNode error:" << e.what();
        m_params[QStringLiteral("lastError")] = QString::fromUtf8(e.what());
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    } catch (...) {
        m_params[QStringLiteral("lastError")] = unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    }
}

RoiShape HistogramEqualizeNode::geometryRoi() const
{
    const int row = m_params.value(QStringLiteral("roiRectRow"), 0).toInt();
    const int col = m_params.value(QStringLiteral("roiRectCol"), 0).toInt();
    const int width = m_params.value(QStringLiteral("roiRectWidth"), 0).toInt();
    const int height = m_params.value(QStringLiteral("roiRectHeight"), 0).toInt();
    RoiShape shape;
    if (width <= 1 || height <= 1)
        return shape;
    shape.type = RoiType::Rect;
    shape.p1 = QPointF(col, row);
    shape.p2 = QPointF(col + width, row + height);
    return shape;
}

void HistogramEqualizeNode::applyGeometryRoi(const RoiShape &shape)
{
    if (shape.type == RoiType::Rect) {
        const QRectF box = QRectF(shape.p1, shape.p2).normalized();
        setParam(QStringLiteral("roiRectRow"), int(box.y()));
        setParam(QStringLiteral("roiRectCol"), int(box.x()));
        setParam(QStringLiteral("roiRectWidth"), qMax(1, int(box.width())));
        setParam(QStringLiteral("roiRectHeight"), qMax(1, int(box.height())));
    } else if (shape.type == RoiType::None) {
        setParam(QStringLiteral("roiRectRow"), 0);
        setParam(QStringLiteral("roiRectCol"), 0);
        setParam(QStringLiteral("roiRectWidth"), 0);
        setParam(QStringLiteral("roiRectHeight"), 0);
    }
}
