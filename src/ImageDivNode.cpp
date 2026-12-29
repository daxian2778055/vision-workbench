#include "ImageDivNode.h"
#include "NodeResultFields.h"
#include "DataObject.h"
#include "OpencvUtil.h"
#include <opencv2/core.hpp>
#include <QtGlobal>

ImageDivNode::ImageDivNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("图像除法"));
    m_type = IMAGE_PROCESSING;
}

void ImageDivNode::init()
{
    HalconNode::init();
    // B2：图像2 不画输入点，改为逻辑槽（订阅绑定注入）
    addInputSlot(QStringLiteral("图像2"), PortDataType::Image);
    registerParams({
        makeDoubleParam(QStringLiteral("value"), 1.0, 0.0001, 255.0,
                        QStringLiteral("除数（未连接图像2时使用）")),
    });
    setParamTooltip(QStringLiteral("value"),
                    QStringLiteral("未连接「图像2」时使用的除数常数（0.0001~255）；连接后按两图逐像素相除"));
}

void ImageDivNode::run(bool)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    // 直接 run()（测试/嵌入调用）不经过 process() 的每轮清场：先作废上一轮原因。
    invalidateRoundReasonFields();
    try {
        if (!m_inputImage.IsInitialized()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("图像除法：缺少输入图像");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        cv::Mat a = OpencvUtil::imageToMatView(ImageFrame(m_inputImage));
        if (a.empty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("图像除法：输入图像无法转换为 OpenCV 矩阵");
            m_params[QStringLiteral("moduleStatus")] = false;
            m_outputImage.Clear();
            return;
        }
        cv::Mat dst;
        if (m_inputData.contains(1) && m_inputData[1] && m_inputData[1]->getImage().IsInitialized()) {
            const cv::Mat bView = OpencvUtil::imageToMatView(m_inputData[1]->getImage());
            if (bView.empty()) {
                m_params[QStringLiteral("lastError")] =
                    QStringLiteral("图像除法：图像2 无法转换为 OpenCV 矩阵");
                m_params[QStringLiteral("moduleStatus")] = false;
                m_outputImage.Clear();
                return;
            }
            if (bView.size() != a.size()) {
                m_params[QStringLiteral("lastError")] =
                    QStringLiteral("图像除法：图像2 尺寸(%1×%2)与输入图像(%3×%4)不一致")
                        .arg(bView.cols).arg(bView.rows).arg(a.cols).arg(a.rows);
                m_params[QStringLiteral("moduleStatus")] = false;
                m_outputImage.Clear();
                return;
            }
            // 既有口径：第二图 0 像素按 1 处理，不产生除零。
            // WS-20：就地改像素前复制到本节点复用缓冲（尺寸/类型一致时 copyTo 不重新分配）。
            bView.copyTo(m_workCopy);
            cv::Mat &b = m_workCopy;
            cv::Mat mask = (b == 0);
            b.setTo(1, mask);
            cv::divide(a, b, dst);
        } else {
            const double v = m_params.value(QStringLiteral("value"), 1.0).toDouble();
            if (qFuzzyIsNull(v)) {
                m_params[QStringLiteral("lastError")] =
                    QStringLiteral("图像除法：除数不能为 0");
                m_params[QStringLiteral("moduleStatus")] = false;
                m_outputImage.Clear();
                return;
            }
            cv::divide(a, v, dst);
        }
        m_outputImage = OpencvUtil::matToImage(dst);
        m_params[QStringLiteral("moduleStatus")] = true;
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("图像除法失败：%1").arg(QString::fromUtf8(e.what()));
        m_params[QStringLiteral("moduleStatus")] = false;
        m_outputImage.Clear();
    } catch (...) {
        m_params[QStringLiteral("lastError")] = unknownExceptionReason();
        m_params[QStringLiteral("moduleStatus")] = false;
        m_outputImage.Clear();
    }
}
