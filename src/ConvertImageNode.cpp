#include "ConvertImageNode.h"
#include "NodeResultFields.h"
#include "DataObject.h"
#include "OpencvUtil.h"
#include <opencv2/core.hpp>

ConvertImageNode::ConvertImageNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("类型转换"));
    m_type = IMAGE_PROCESSING;
}

void ConvertImageNode::init()
{
    HalconNode::init();
    registerParams({
        makeEnumParam(QStringLiteral("targetType"), 0,
                      {QStringLiteral("byte"), QStringLiteral("int1"), QStringLiteral("int2"),
                       QStringLiteral("uint2"), QStringLiteral("int4"), QStringLiteral("real")},
                      QStringLiteral("目标类型")),
    });
    setParamTooltip(QStringLiteral("targetType"),
                    QStringLiteral("输出像素类型：byte/int1/int2/uint2/int4/real，按 OpenCV 类型转换规则映射"));
}

void ConvertImageNode::run(bool)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    // 直接 run()（测试/嵌入调用）不经过 process() 的每轮清场：先作废上一轮原因。
    invalidateRoundReasonFields();
    try {
        if (!m_inputImage.IsInitialized()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("类型转换：缺少输入图像");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        cv::Mat src = OpencvUtil::imageToMatView(ImageFrame(m_inputImage));
        if (src.empty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("类型转换：输入图像无法转换为 OpenCV 矩阵");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        const int idx = qBound(0, m_params.value(QStringLiteral("targetType"), 0).toInt(), 5);
        int dtype = CV_8U;
        switch (idx) {
        case 1: dtype = CV_8S; break;
        case 2: dtype = CV_16S; break;
        case 3: dtype = CV_16U; break;
        case 4: dtype = CV_32S; break;
        case 5: dtype = CV_32F; break;
        default: dtype = CV_8U; break;
        }
        cv::Mat conv;
        src.convertTo(conv, dtype);
        m_outputImage = OpencvUtil::matToImage(conv);
        m_params[QStringLiteral("moduleStatus")] = true;
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("类型转换失败：%1").arg(QString::fromUtf8(e.what()));
        m_params[QStringLiteral("moduleStatus")] = false;
        m_outputImage.Clear();
    } catch (...) {
        m_params[QStringLiteral("lastError")] = unknownExceptionReason();
        m_params[QStringLiteral("moduleStatus")] = false;
        m_outputImage.Clear();
    }
}
