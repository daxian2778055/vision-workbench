#include "OpencvPixelStatsNode.h"
#include "NodeResultFields.h"
#include "OpencvUtil.h"
#include "DataObject.h"
#include "AppLog.h"
#include <opencv2/imgproc.hpp>
#include <QWidget>

OpencvPixelStatsNode::OpencvPixelStatsNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("灰度统计"));
    m_type = IMAGE_PROCESSING;
}

void OpencvPixelStatsNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("最小灰度"), PortDataType::Number);
    addOutputPort(QStringLiteral("最大灰度"), PortDataType::Number);
    addOutputPort(QStringLiteral("平均灰度"), PortDataType::Number);
    registerParams({});
    m_params[QStringLiteral("minGray")] = 0.0;
    m_params[QStringLiteral("maxGray")] = 0.0;
    m_params[QStringLiteral("meanGray")] = 0.0;
    m_params[QStringLiteral("moduleStatus")] = true;
}

void OpencvPixelStatsNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    try {
        // 直接 run 入口先作废上一轮原因字段：失败→成功后不得残留旧 lastError。
        invalidateRoundReasonFields();
        // 每轮先清空上一轮统计结果与输出端口，失败时不得残留旧读数。
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
        setOutputData(2, QSharedPointer<DataObject>());
        setOutputData(3, QSharedPointer<DataObject>());
        m_params[QStringLiteral("minGray")] = 0.0;
        m_params[QStringLiteral("maxGray")] = 0.0;
        m_params[QStringLiteral("meanGray")] = 0.0;
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral("灰度统计：缺少输入图像");
            m_params["moduleStatus"] = false;
            return;
        }
        cv::Mat mat = OpencvUtil::imageToMatView(input);
        if (mat.empty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("灰度统计：输入图像无法转换为 OpenCV 矩阵（仅支持单通道或三通道图像）");
            m_params["moduleStatus"] = false;
            return;
        }
        if (mat.channels() != 1 && mat.channels() != 3) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("灰度统计：仅支持单通道或三通道图像（当前 %1 通道）")
                    .arg(mat.channels());
            m_params["moduleStatus"] = false;
            return;
        }
        if (mat.channels() == 3) cv::cvtColor(mat, mat, cv::COLOR_BGR2GRAY);

        double minV = 0.0, maxV = 0.0;
        cv::minMaxLoc(mat, &minV, &maxV);
        const double meanV = cv::mean(mat)[0];

        m_params[QStringLiteral("minGray")] = minV;
        m_params[QStringLiteral("maxGray")] = maxV;
        m_params[QStringLiteral("meanGray")] = meanV;
        m_params["moduleStatus"] = true;
        m_outputImage = m_inputImage;

        auto minObj = QSharedPointer<DataObject>::create();
        minObj->setValue(minV);
        setOutputData(1, minObj);
        auto maxObj = QSharedPointer<DataObject>::create();
        maxObj->setValue(maxV);
        setOutputData(2, maxObj);
        auto meanObj = QSharedPointer<DataObject>::create();
        meanObj->setValue(meanV);
        setOutputData(3, meanObj);
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] =
            QString::fromUtf8(e.what());   // 原因到面板（2026-10-26）
        VFP_DEBUG << "OpencvPixelStatsNode error:" << e.what();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    } catch (...) {
        m_params[QStringLiteral("lastError")] = unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    }
}

QWidget *OpencvPixelStatsNode::createParamPanel()
{
    return createAutoParamPanel();
}

void OpencvPixelStatsNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

QVector<NodeResultField> OpencvPixelStatsNode::resultDisplayFields() const
{
    // VM「模块结果」口径：模块级 耗时/模块状态 + 灰度统计三项。
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("minGray"), QStringLiteral("最小灰度"), QString(), 0)
           << resultValue(QStringLiteral("maxGray"), QStringLiteral("最大灰度"), QString(), 0)
           << resultValue(QStringLiteral("meanGray"), QStringLiteral("平均灰度"), QString(), 2);
    return fields;
}
