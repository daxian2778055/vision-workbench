#include "OpencvCropNode.h"
#include "NodeResultFields.h"
#include "OpencvUtil.h"
#include "DataObject.h"
#include "AppLog.h"
#include <opencv2/imgproc.hpp>
#include <QWidget>

OpencvCropNode::OpencvCropNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("ROI裁剪"));
    m_type = IMAGE_PROCESSING;
}

void OpencvCropNode::init()
{
    HalconNode::init();
    addOutputPort(QStringLiteral("裁剪图"), PortDataType::Image);
    registerParams({
        makeIntParam(QStringLiteral("row"), 0, 0, 100000,
                     QStringLiteral("裁剪区域行起点"), QStringLiteral("px")),
        makeIntParam(QStringLiteral("column"), 0, 0, 100000,
                     QStringLiteral("裁剪区域列起点"), QStringLiteral("px")),
        makeIntParam(QStringLiteral("height"), 100, 1, 100000,
                     QStringLiteral("裁剪高度"), QStringLiteral("px")),
        makeIntParam(QStringLiteral("width"), 100, 1, 100000,
                     QStringLiteral("裁剪宽度"), QStringLiteral("px")),
    });
    setParamTooltip(QStringLiteral("row"),
                    QStringLiteral("裁剪区域起始行坐标（像素）"));
    setParamTooltip(QStringLiteral("column"),
                    QStringLiteral("裁剪区域起始列坐标（像素）"));
    setParamTooltip(QStringLiteral("height"),
                    QStringLiteral("裁剪区域高度（像素）"));
    setParamTooltip(QStringLiteral("width"),
                    QStringLiteral("裁剪区域宽度（像素）"));
}

void OpencvCropNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    m_params[QStringLiteral("lastError")] = QString();
    m_params.remove(QStringLiteral("roiEffectiveCol"));
    m_params.remove(QStringLiteral("roiEffectiveRow"));
    m_params.remove(QStringLiteral("roiEffectiveWidth"));
    m_params.remove(QStringLiteral("roiEffectiveHeight"));
    m_outputImage.Clear();
    setOutputData(1, QSharedPointer<DataObject>());
    try {
        ImageFrame input(m_inputImage);
        if (!input.IsInitialized()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("ROI裁剪：缺少输入图像");
            m_params["moduleStatus"] = false;
            return;
        }
        cv::Mat mat = OpencvUtil::imageToMatView(input);
        if (mat.empty()) {
            m_params[QStringLiteral("lastError")] = QStringLiteral(
                "ROI裁剪：输入图像无法转换为 OpenCV 矩阵（仅支持单通道或三通道图像）");
            m_params["moduleStatus"] = false;
            return;
        }

        const int row = m_params.value(QStringLiteral("row"), 0).toInt();
        const int col = m_params.value(QStringLiteral("column"), 0).toInt();
        const int h = m_params.value(QStringLiteral("height"), 100).toInt();
        const int w = m_params.value(QStringLiteral("width"), 100).toInt();

        // 边界钳制：区域不超出图像范围
        const int x = qBound(0, col, mat.cols - 1);
        const int y = qBound(0, row, mat.rows - 1);
        const int cw = qBound(1, w, mat.cols - x);
        const int ch = qBound(1, h, mat.rows - y);

        cv::Mat cropped = mat(cv::Rect(x, y, cw, ch)).clone();
        // Y2：回显必须与实际输出同口径。原来 geometryRoi 直接读未钳制的配置值，
        // 裁剪框越界时结果表显示"区域在图外 100×100"，实际拿到的却是最后一列。
        m_params[QStringLiteral("roiEffectiveCol")] = x;
        m_params[QStringLiteral("roiEffectiveRow")] = y;
        m_params[QStringLiteral("roiEffectiveWidth")] = cw;
        m_params[QStringLiteral("roiEffectiveHeight")] = ch;
        if (cropped.empty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("ROI裁剪：裁剪结果为空");
            m_params["moduleStatus"] = false;
            m_outputImage.Clear();
            return;
        }
        m_params["moduleStatus"] = true;
        m_outputImage = OpencvUtil::matToImage(cropped);

        auto outObj = QSharedPointer<DataObject>::create();
        outObj->setImage(m_outputImage);
        setOutputData(1, outObj);
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("ROI裁剪失败：") + QString::fromUtf8(e.what());
        VFP_DEBUG << "OpencvCropNode error:" << e.what();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    } catch (...) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("ROI裁剪失败：") + unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
        setOutputData(1, QSharedPointer<DataObject>());
    }
}

QWidget *OpencvCropNode::createParamPanel()
{
    return createAutoParamPanel();
}

void OpencvCropNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

RoiShape OpencvCropNode::geometryRoi() const
{
    RoiShape s;
    s.type = RoiType::Rect;
    const double col = m_params.value(QStringLiteral("roiEffectiveCol"),
                                      m_params.value(QStringLiteral("column"), 0)).toDouble();
    const double row = m_params.value(QStringLiteral("roiEffectiveRow"),
                                      m_params.value(QStringLiteral("row"), 0)).toDouble();
    const double w = m_params.value(QStringLiteral("roiEffectiveWidth"),
                                    m_params.value(QStringLiteral("width"), 100)).toDouble();
    const double h = m_params.value(QStringLiteral("roiEffectiveHeight"),
                                    m_params.value(QStringLiteral("height"), 100)).toDouble();
    s.p1 = QPointF(col, row);
    s.p2 = QPointF(col + w, row + h);
    return s;
}

void OpencvCropNode::applyGeometryRoi(const RoiShape &shape)
{
    if (shape.type == RoiType::None)
        return;
    QRectF r;
    if (shape.type == RoiType::Rect || shape.type == RoiType::RotatedRect)
        r = roiAxisAlignedBounds(shape);
    else
        return;
    if (r.width() < 1 || r.height() < 1)
        return;
    setParam(QStringLiteral("column"), int(r.x() + 0.5));
    setParam(QStringLiteral("row"), int(r.y() + 0.5));
    setParam(QStringLiteral("width"), qMax(1, int(r.width() + 0.5)));
    setParam(QStringLiteral("height"), qMax(1, int(r.height() + 0.5)));
    // 用户重新框选后，上一轮的钳制回显必须失效，等下一次 run 重新计算
    m_params.remove(QStringLiteral("roiEffectiveCol"));
    m_params.remove(QStringLiteral("roiEffectiveRow"));
    m_params.remove(QStringLiteral("roiEffectiveWidth"));
    m_params.remove(QStringLiteral("roiEffectiveHeight"));
}
