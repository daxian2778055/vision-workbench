#include "CornerNode.h"
#include "DataObject.h"
#include "Port.h"
#include "OpencvUtil.h"
#include <opencv2/imgproc.hpp>

CornerNode::CornerNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("角点检测"));
    m_type = SHAPE_ANALYSIS;
}

void CornerNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("角点"), PortDataType::XLD);
    addOutputPort(QStringLiteral("坐标"), PortDataType::String);
    registerParams({
        makeDoubleParam(QStringLiteral("sigmaGrad"), 1.0, 0.1, 10.0,
                        QStringLiteral("梯度平滑σ")),
        makeDoubleParam(QStringLiteral("sigmaSmooth"), 1.5, 0.1, 10.0,
                        QStringLiteral("平滑σ")),
        makeDoubleParam(QStringLiteral("alpha"), 0.08, 0.0, 1.0,
                        QStringLiteral("Harris系数")),
        makeDoubleParam(QStringLiteral("threshold"), 500.0, 0.0, 100000.0,
                        QStringLiteral("响应阈值")),
    });
    setParamTooltip(QStringLiteral("sigmaGrad"),
                    QStringLiteral("梯度平滑的高斯标准差"));
    setParamTooltip(QStringLiteral("sigmaSmooth"),
                    QStringLiteral("响应平滑的高斯标准差"));
    setParamTooltip(QStringLiteral("alpha"),
                    QStringLiteral("Harris 响应中的系数"));
    setParamTooltip(QStringLiteral("threshold"),
                    QStringLiteral("角点响应的判定阈值"));
}

void CornerNode::run(bool)
{
    try {
        if (!m_inputImage.IsInitialized()) return;
        cv::Mat src = OpencvUtil::imageToMatView(ImageFrame(m_inputImage));
        if (src.empty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("角点检测：输入图像无法转换为 OpenCV 矩阵（仅支持单通道或三通道图像）");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            setOutputData(2, QSharedPointer<DataObject>());
            return;
        }
        if (src.channels() != 1 && src.channels() != 3) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("角点检测：仅支持单通道或三通道图像（当前 %1 通道）")
                    .arg(src.channels());
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            setOutputData(1, QSharedPointer<DataObject>());
            setOutputData(2, QSharedPointer<DataObject>());
            return;
        }
        {
            QString depthWhy;
            if (!OpencvUtil::requireGray8(src, &depthWhy)) {
                m_params[QStringLiteral("lastError")] =
                    QStringLiteral("角点检测：") + depthWhy;
                m_params[QStringLiteral("moduleStatus")] = false;
                m_outputImage.Clear();
                setOutputData(1, QSharedPointer<DataObject>());
                setOutputData(2, QSharedPointer<DataObject>());
                return;
            }
        }
        cv::Mat gray;
        if (src.channels() == 3)
            cv::cvtColor(src, gray, cv::COLOR_BGR2GRAY);
        else
            gray = src;

        const double quality = qBound(0.001, m_params.value(QStringLiteral("threshold"), 500.0).toDouble() / 100000.0, 1.0);
        std::vector<cv::Point2f> corners;
        cv::goodFeaturesToTrack(gray, corners, 200, quality, 5.0);

        cv::Mat vis = src.clone();
        if (vis.channels() == 1)
            cv::cvtColor(vis, vis, cv::COLOR_GRAY2BGR);
        QStringList coords;
        for (const auto &pt : corners) {
            cv::drawMarker(vis, cv::Point(int(pt.x), int(pt.y)), cv::Scalar(0, 255, 0),
                           cv::MARKER_CROSS, 10, 1);
            coords << QStringLiteral("(%1,%2)").arg(pt.x, 0, 'f', 1).arg(pt.y, 0, 'f', 1);
        }

        auto strObj = QSharedPointer<DataObject>::create();
        strObj->setType(DataObject::DataType::String);
        strObj->setData(QStringLiteral("角点数: %1\n%2").arg(corners.size()).arg(coords.join(QLatin1Char(' '))));
        setOutputData(2, strObj);
        setOutputData(1, QSharedPointer<DataObject>());
        m_outputImage = OpencvUtil::matToImage(vis);
    } catch (const std::exception &e) {
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
        setOutputData(2, QSharedPointer<DataObject>());
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("角点检测：") + QString::fromUtf8(e.what());
        m_params[QStringLiteral("moduleStatus")] = false;
    }
}
