#include "OpencvAdaptiveThresholdNode.h"
#include "NodeResultFields.h"
#include "OpencvUtil.h"
#include "DataObject.h"
#include "AppLog.h"
#include <opencv2/imgproc.hpp>
#include <QWidget>

OpencvAdaptiveThresholdNode::OpencvAdaptiveThresholdNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("自适应阈值"));
    m_type = IMAGE_PROCESSING;
}

void OpencvAdaptiveThresholdNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("二值图"), PortDataType::Image);
    addOutputPort(QStringLiteral("前景像素数"), PortDataType::Number);
    registerParams({
        makeEnumParam(QStringLiteral("direction"), 0, QStringList{"暗变亮", "亮变暗"},
                      QStringLiteral("提取方向（暗变亮=前景为暗区域）")),
        makeIntParam(QStringLiteral("blockSize"), 15, 3, 99,
                     QStringLiteral("邻域块大小（奇数）"), QStringLiteral("px")),
        makeIntParam(QStringLiteral("offset"), 5, -20, 20,
                     QStringLiteral("灰度偏移 C")),
    });
    setParamTooltip(QStringLiteral("direction"),
                    QStringLiteral("提取方向：暗变亮=前景取暗于局部阈值的像素；亮变暗=前景取亮于局部阈值的像素"));
    setParamTooltip(QStringLiteral("blockSize"),
                    QStringLiteral("计算局部阈值时使用的邻域块大小（奇数）"));
    setParamTooltip(QStringLiteral("offset"),
                    QStringLiteral("局部阈值上的灰度偏移 C"));
    m_params[QStringLiteral("foregroundPixels")] = 0;
}

void OpencvAdaptiveThresholdNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    try {
        // 直接 run 入口先作废上一轮原因字段：失败→成功后不得残留旧 lastError。
        invalidateRoundReasonFields();
        // 每轮先清空上一轮结果字段/端口，失败时不得残留旧像素数。
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
        setOutputData(2, QSharedPointer<DataObject>());
        m_params[QStringLiteral("foregroundPixels")] = 0;
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("自适应阈值：缺少输入图像");
            m_params["moduleStatus"] = false;
            return;
        }
        cv::Mat mat = OpencvUtil::imageToMatView(input);
        if (mat.empty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("自适应阈值：输入图像无法转换为 OpenCV 矩阵（仅支持单通道或三通道图像）");
            m_params["moduleStatus"] = false;
            return;
        }
        // Y2：cv::adaptiveThreshold 硬性要求 CV_8UC1；同族已统一用可操作提示拒绝非 8 位，
        // 这里放任它抛 OpenCV assert 会让现场拿到不可操作的英文堆栈。
        {
            QString depthWhy;
            if (!OpencvUtil::requireGray8(mat, &depthWhy))
                throw std::runtime_error(depthWhy.toStdString());
        }
        if (mat.channels() != 1 && mat.channels() != 3) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("自适应阈值：仅支持单通道或三通道图像（当前 %1 通道）")
                    .arg(mat.channels());
            m_params["moduleStatus"] = false;
            return;
        }
        if (mat.channels() == 3) {
            cv::cvtColor(mat, mat, cv::COLOR_BGR2GRAY);
        }

        const int direction = m_params.value(QStringLiteral("direction"), 0).toInt();
        int block = qBound(3, m_params.value(QStringLiteral("blockSize"), 15).toInt() | 1, 99);
        const double offset = m_params.value(QStringLiteral("offset"), 5).toInt();

        cv::Mat bin;
        // 暗变亮（提取暗区域）：THRESH_BINARY_INV；亮变暗（提取亮区域）：THRESH_BINARY
        const int type = (direction == 0) ? cv::THRESH_BINARY_INV : cv::THRESH_BINARY;
        cv::adaptiveThreshold(mat, bin, 255, cv::ADAPTIVE_THRESH_MEAN_C, type, block, offset);

        const int fg = static_cast<int>(cv::countNonZero(bin));
        m_params[QStringLiteral("foregroundPixels")] = fg;
        m_params["moduleStatus"] = true;

        m_outputImage = m_inputImage;
        auto binObj = QSharedPointer<DataObject>::create();
        binObj->setImage(OpencvUtil::matToImage(bin));
        setOutputData(1, binObj);
        auto numObj = QSharedPointer<DataObject>::create();
        numObj->setValue(double(fg));
        setOutputData(2, numObj);
    } catch (const std::exception &e) {
        VFP_DEBUG << "OpencvAdaptiveThresholdNode error:" << e.what();
        m_params[QStringLiteral("lastError")] = QString::fromUtf8(e.what());   // 原因到面板（2026-10-26）
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    } catch (...) {
        m_params[QStringLiteral("lastError")] = unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    }
}

QWidget *OpencvAdaptiveThresholdNode::createParamPanel()
{
    return createAutoParamPanel();
}

void OpencvAdaptiveThresholdNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}
