#include "OpencvImageArithNode.h"
#include "NodeResultFields.h"
#include "OpencvUtil.h"
#include "DataObject.h"
#include "AppLog.h"
#include <opencv2/imgproc.hpp>
#include <QWidget>
#include <cmath>

OpencvImageArithNode::OpencvImageArithNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("图像运算"));
    m_type = IMAGE_PROCESSING;
}

void OpencvImageArithNode::init()
{
    HalconNode::init();
    // Y1：运算对象=图像时第二路输入走逻辑槽（画布仍只 1 个可见输入点）。
    // 旧版没有这个槽 ⇒ setInputBinding 直接 return，m_inputData[1] 永不注入，图像分支恒判红。
    addInputSlot(QStringLiteral("图像2"), PortDataType::Image);
    addOutputPort(QStringLiteral("结果图"), PortDataType::Image);
    registerParams({
        makeEnumParam(QStringLiteral("op"), 0, QStringList{"加法", "减法", "乘法", "除法"},
                      QStringLiteral("运算类型")),
        makeEnumParam(QStringLiteral("operandType"), 0, QStringList{"常数", "图像"},
                      QStringLiteral("运算对象")),
        makeDoubleParam(QStringLiteral("constant"), 0.0, -1000.0, 1000.0,
                        QStringLiteral("常数（operandType=常数 时有效）")),
    });
    setParamTooltip(QStringLiteral("op"),
                    QStringLiteral("图像运算类型：0=加法；1=减法；2=乘法；3=除法"));
    setParamTooltip(QStringLiteral("operandType"),
                    QStringLiteral("运算对象：0=常数；1=第二路图像"));
    setParamTooltip(QStringLiteral("constant"),
                    QStringLiteral("运算对象为常数时使用的数值"));
    m_params[QStringLiteral("moduleStatus")] = true;
}

void OpencvImageArithNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    m_params[QStringLiteral("lastError")] = QString();
    m_outputImage.Clear();
    setOutputData(1, QSharedPointer<DataObject>());
    try {
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("图像运算：缺少输入图像");
            m_params["moduleStatus"] = false;
            return;
        }
        cv::Mat a = OpencvUtil::imageToMatView(input);
        if (a.empty()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral(
                "图像运算：输入图像无法转换为 OpenCV 矩阵（仅支持单通道或三通道图像）");
            m_params["moduleStatus"] = false;
            return;
        }
        if (a.channels() == 3) cv::cvtColor(a, a, cv::COLOR_BGR2GRAY);

        const int op = m_params.value(QStringLiteral("op"), 0).toInt();
        const int operandType = m_params.value(QStringLiteral("operandType"), 0).toInt();
        const double c = m_params.value(QStringLiteral("constant"), 0.0).toDouble();
        if (!std::isfinite(c)) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("图像运算：常数必须是有限数");
            m_params["moduleStatus"] = false;
            return;
        }

        cv::Mat b;
        if (operandType == 1) {
            // 图像运算对象：取端口 1（第二输入图像）
            if (!m_inputData.contains(1) || !m_inputData[1]
                || !m_inputData[1]->getImage().IsInitialized()) {
                m_params[QStringLiteral("lastError")] =
                    QStringLiteral("图像运算：缺少第二图像输入（逻辑槽「图像2」未连接）");
                m_params["moduleStatus"] = false;
                return;
            }
            const cv::Mat bView = OpencvUtil::imageToMatView(m_inputData[1]->getImage());
            if (bView.empty()) {
                m_params[QStringLiteral("lastError")] = QStringLiteral(
                    "图像运算：第二图像无法转换为 OpenCV 矩阵（仅支持单通道或三通道图像）");
                m_params["moduleStatus"] = false;
                return;
            }
            if (bView.size() != a.size()) {
                m_params[QStringLiteral("lastError")] =
                    QStringLiteral("图像运算：两幅图像尺寸不一致（%1×%2 vs %3×%4）")
                        .arg(a.cols).arg(a.rows).arg(bView.cols).arg(bView.rows);
                m_params["moduleStatus"] = false;
                return;
            }
            // WS-20：灰度化/类型转换可能就地写回，先复制到本节点复用缓冲（不重新分配）。
            if (bView.channels() == 3)
                cv::cvtColor(bView, m_workCopy, cv::COLOR_BGR2GRAY);
            else
                bView.copyTo(m_workCopy);
            b = m_workCopy;
            if (b.type() != a.type())
                b.convertTo(b, a.type());
        }

        cv::Mat out;
        switch (op) {
        case 0:  // 加
            if (operandType == 1) cv::add(a, b, out);
            else { cv::Mat k = cv::Mat(a.size(), a.type(), cv::Scalar(c)); cv::add(a, k, out); }
            break;
        case 1:  // 减
            if (operandType == 1) cv::subtract(a, b, out);
            else { cv::Mat k = cv::Mat(a.size(), a.type(), cv::Scalar(c)); cv::subtract(a, k, out); }
            break;
        case 2:  // 乘
            if (operandType == 1) cv::multiply(a, b, out);
            else cv::multiply(a, c, out);
            break;
        case 3:  // 除
            if (operandType == 1) {
                // Y1：除数图含 0 时不再静默把 0 改成 1 返回分子（与注释也不符），
                // 而是显式判红——常数除零早就判红，两条通路必须同口径。
                cv::Mat zeroMask;
                cv::compare(b, 0, zeroMask, cv::CMP_EQ);
                if (cv::countNonZero(zeroMask) > 0) {
                    m_params[QStringLiteral("lastError")] =
                        QStringLiteral("图像运算：除数图像含 0 像素，无法做除法");
                    m_params["moduleStatus"] = false;
                    return;
                }
                cv::divide(a, b, out);
            } else {
                // 常数除法：检查常数是否为零
                if (qFuzzyIsNull(c)) {
                    m_params[QStringLiteral("lastError")] =
                        QStringLiteral("图像运算：除数常数为 0");
                    VFP_DEBUG << "OpencvImageArithNode: 除数常数为零，跳过除法运算";
                    m_params["moduleStatus"] = false;
                    return;
                }
                cv::divide(a, c, out);
            }
            break;
        }
        if (out.empty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("图像运算：结果为空");
            m_params["moduleStatus"] = false;
            m_outputImage.Clear();
            return;
        }
        m_params["moduleStatus"] = true;
        m_outputImage = m_inputImage;
        auto outObj = QSharedPointer<DataObject>::create();
        outObj->setImage(OpencvUtil::matToImage(out));
        setOutputData(1, outObj);
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("图像运算失败：") + QString::fromUtf8(e.what());
        VFP_DEBUG << "OpencvImageArithNode error:" << e.what();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    } catch (...) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("图像运算失败：") + unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    }
}

QWidget *OpencvImageArithNode::createParamPanel()
{
    return createAutoParamPanel();
}

void OpencvImageArithNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}
