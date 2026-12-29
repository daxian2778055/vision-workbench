#include "OpencvEdgeNode.h"
#include "NodeResultFields.h"
#include "OpencvUtil.h"
#include "DataObject.h"
#include "AppLog.h"
#include <opencv2/imgproc.hpp>
#include <stdexcept>
#include <QWidget>

OpencvEdgeNode::OpencvEdgeNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("边缘检测"));
    m_type = SHAPE_ANALYSIS;
}

void OpencvEdgeNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("边缘图"), PortDataType::Image);
    addOutputPort(QStringLiteral("边缘像素数"), PortDataType::Number);
    registerParams({
        makeIntParam(QStringLiteral("lowThreshold"), 50, 0, 1000,
                     QStringLiteral("Canny 低阈值")),
        makeIntParam(QStringLiteral("highThreshold"), 150, 0, 1000,
                     QStringLiteral("Canny 高阈值")),
        makeIntParam(QStringLiteral("gaussKernel"), 3, 1, 31,
                     QStringLiteral("高斯预滤波核（1=不滤波）")),
    });
    setParamTooltip(QStringLiteral("lowThreshold"),
                    QStringLiteral("Canny 低阈值，低于它的梯度被抑制"));
    setParamTooltip(QStringLiteral("highThreshold"),
                    QStringLiteral("Canny 高阈值，高于它的梯度被保留"));
    setParamTooltip(QStringLiteral("gaussKernel"),
                    QStringLiteral("高斯预滤波核大小（1=不做预滤波）"));
    m_params[QStringLiteral("edgePixels")] = 0;
}

void OpencvEdgeNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    try {
        // 直接 run 入口先作废上一轮原因字段：失败→成功后不得残留旧 lastError。
        invalidateRoundReasonFields();
        // 每轮先清空上一轮结果字段/端口，失败时不得残留旧边缘像素数。
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
        setOutputData(2, QSharedPointer<DataObject>());
        m_params[QStringLiteral("edgePixels")] = 0;
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("边缘检测：缺少输入图像");
            m_params["moduleStatus"] = false;
            return;
        }
        cv::Mat mat = OpencvUtil::imageToMatView(input);
        if (mat.empty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("边缘检测：输入图像无法转换为 OpenCV 矩阵（仅支持单通道或三通道图像）");
            m_params["moduleStatus"] = false;
            return;
        }
        {
            QString depthWhy;
            if (!OpencvUtil::requireGray8(mat, &depthWhy))
                throw std::runtime_error(depthWhy.toStdString());
        }
        if (mat.channels() != 1 && mat.channels() != 3) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("边缘检测：仅支持单通道或三通道图像（当前 %1 通道）")
                    .arg(mat.channels());
            m_params["moduleStatus"] = false;
            return;
        }
        if (mat.channels() == 3) {
            cv::cvtColor(mat, mat, cv::COLOR_BGR2GRAY);
        }
        const int low = m_params.value(QStringLiteral("lowThreshold"), 50).toInt();
        const int high = m_params.value(QStringLiteral("highThreshold"), 150).toInt();
        const int gk = m_params.value(QStringLiteral("gaussKernel"), 3).toInt();

        // WS-20：mat 是输入帧的只读视图，平滑结果必须写进本节点复用缓冲；若直接
        // smoothed = mat 再 GaussianBlur(mat, smoothed, ...)，尺寸/类型一致时 OpenCV
        // 不重新分配，会就地改写上游已发布帧。
        cv::Mat smoothed;
        if (gk > 1) {
            const int k = gk | 1;
            cv::GaussianBlur(mat, m_smoothed, cv::Size(k, k), 0);
            smoothed = m_smoothed;
        } else {
            smoothed = mat;
        }
        cv::Mat edges;
        cv::Canny(smoothed, edges, low, high);

        const int edgeCount = static_cast<int>(cv::countNonZero(edges));
        m_params[QStringLiteral("edgePixels")] = edgeCount;
        m_params["moduleStatus"] = true;

        m_outputImage = m_inputImage;
        auto edgeObj = QSharedPointer<DataObject>::create();
        edgeObj->setImage(OpencvUtil::matToImage(edges));
        setOutputData(1, edgeObj);
        auto numObj = QSharedPointer<DataObject>::create();
        numObj->setValue(double(edgeCount));
        setOutputData(2, numObj);
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] =
            QString::fromUtf8(e.what());   // 原因到面板（2026-10-26）
        VFP_DEBUG << "OpencvEdgeNode error:" << e.what();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    } catch (...) {
        m_params[QStringLiteral("lastError")] = unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    }
}

QWidget *OpencvEdgeNode::createParamPanel()
{
    return createAutoParamPanel();
}

void OpencvEdgeNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

QVector<NodeResultField> OpencvEdgeNode::resultDisplayFields() const
{
    // VM「模块结果」口径：模块级 耗时/模块状态 + 边缘像素数。
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("edgePixels"), QStringLiteral("边缘像素数"),
                          QString(), 0);
    return fields;
}
